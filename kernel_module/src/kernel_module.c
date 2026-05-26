#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <asm/io.h>

MODULE_INFO(intree, "Y");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Bartlomiej Gorski");
MODULE_DESCRIPTION("PROCFS kernel module for SYKOM Project");
MODULE_VERSION("0.02");

/* Adres bazowy ukladu gpioemu w przestrzeni MMIO QEMU. */
#define SYKT_GPIO_BASE_ADDR  0x00100000
#define SYKT_GPIO_SIZE       0x8000

/* Wartosc zapisywana przy unload modulu, zeby QEMU moglo zakonczyc test. */
#define SYKT_EXIT            0x3333
#define SYKT_EXIT_CODE       0x7f

/* Offsety rejestrow zgodne ze specyfikacja projektu. */
#define REG_A1_LO            0x00f0
#define REG_A1_HI            0x00f8
#define REG_A2_LO            0x0100
#define REG_A2_HI            0x0108
#define REG_STATUS           0x0110
#define REG_RES_LO           0x0118
#define REG_RES_HI           0x0120
#define REG_CTRL             0x0128

#define CTRL_START           0x00000001
#define CTRL_CLEAR           0x00000002

/* Bity STATUS zwracane przez gpioemu.v. */
#define STATUS_BUSY          0x00000001
#define STATUS_DONE          0x00000002
#define STATUS_ZERO          0x00000004
#define STATUS_UNDERFLOW     0x00000008
#define STATUS_OVERFLOW      0x00000010
#define STATUS_BAD_CTRL      0x00000020
#define STATUS_NEGATIVE      0x00000040

#define PROC_DIR_NAME        "sykom"
#define SCALE                10000ULL
#define FP_BIAS              16383
#define USER_BUF_SIZE        256
#define STATUS_TIMEOUT_US    5000000

/* baseptr jest wirtualnym adresem jadra po ioremap pamieci MMIO. */
static void __iomem *baseptr;

/* Uchwyty do wpisow /proc/sykom, potrzebne przy sprzataniu modulu. */
static struct proc_dir_entry *proc_dir;
static struct proc_dir_entry *proc_a1;
static struct proc_dir_entry *proc_a2;
static struct proc_dir_entry *proc_res;
static struct proc_dir_entry *proc_status;
static struct proc_dir_entry *proc_ctrl;

/* Ostatnie slowa argumentow/wyniku trzymane pomocniczo po stronie modulu. */
static u64 arg1_word;
static u64 arg2_word;
static u64 result_word;
static u32 last_status;

/* Zapis pojedynczego rejestru 32-bitowego gpioemu. */
static void hw_write(u32 off, u32 val)
{
	writel(val, baseptr + off);
}

/* Odczyt pojedynczego rejestru 32-bitowego gpioemu. */
static u32 hw_read(u32 off)
{
	return readl(baseptr + off);
}

/* Zapis slowa 64-bitowego jako dwoch rejestrow 32-bitowych high/low. */
static void hw_write_word(u32 hi_off, u32 lo_off, u64 word)
{
	hw_write(hi_off, (u32)(word >> 32));
	hw_write(lo_off, (u32)word);
}

/* Odczyt slowa 64-bitowego jako dwoch rejestrow 32-bitowych high/low. */
static u64 hw_read_word(u32 hi_off, u32 lo_off)
{
	u64 hi = hw_read(hi_off);
	u64 lo = hw_read(lo_off);

	return (hi << 32) | lo;
}

/*
 * Parser tekstu naukowego z PROCFS, np. "1.2500e3".
 * Wynikiem jest liczba calkowita przeskalowana przez SCALE=10000.
 */
static int parse_sci_scaled(const char *buf, u64 *scaled, bool *negative)
{
	u64 value = 0;
	int decimals = 0;
	int exp10 = 0;
	int exp_sign = 1;
	bool seen_digit = false;
	bool after_dot = false;

	*negative = false;

	while (*buf == ' ' || *buf == '\t')
		buf++;
	if (*buf == '-') {
		*negative = true;
		buf++;
	} else if (*buf == '+') {
		buf++;
	}

	while ((*buf >= '0' && *buf <= '9') || *buf == '.') {
		if (*buf == '.') {
			if (after_dot)
				return -EINVAL;
			after_dot = true;
			buf++;
			continue;
		}
		seen_digit = true;
		if (value <= 1000000000000ULL)
			value = value * 10 + (*buf - '0');
		if (after_dot)
			decimals++;
		buf++;
	}

	if (!seen_digit)
		return -EINVAL;

	if (*buf == 'e' || *buf == 'E') {
		buf++;
		if (*buf == '-') {
			exp_sign = -1;
			buf++;
		} else if (*buf == '+') {
			buf++;
		}
		if (*buf < '0' || *buf > '9')
			return -EINVAL;
		while (*buf >= '0' && *buf <= '9') {
			exp10 = exp10 * 10 + (*buf - '0');
			if (exp10 > 100)
				return -ERANGE;
			buf++;
		}
	}

	while (*buf == ' ' || *buf == '\t' || *buf == '\n')
		buf++;
	if (*buf != '\0')
		return -EINVAL;

	exp10 = exp_sign * exp10 - decimals;
	/* Najpierw doklejamy cztery cyfry ulamkowe, potem stosujemy exponent 10. */
	if (value > ULLONG_MAX / SCALE)
		return -ERANGE;
	value *= SCALE;
	while (exp10 > 0) {
		if (value > ULLONG_MAX / 10)
			return -ERANGE;
		value *= 10;
		exp10--;
	}
	while (exp10 < 0) {
		value = div_u64(value, 10);
		exp10++;
	}

	*scaled = value;
	return 0;
}

/*
 * Zamienia tekst uzytkownika na 64-bitowe slowo w formacie gpioemu:
 * sign | mantysa Q1.47 | exponent+bias.
 */
static int encode_fp_text(const char *buf, u64 *word)
{
	u64 scaled;
	u64 norm;
	u64 num;
	u32 den;
	u32 rem32;
	u64 q;
	u64 mant;
	int exp = 0;
	int shift;
	bool negative;
	int ret;

	ret = parse_sci_scaled(buf, &scaled, &negative);
	if (ret)
		return ret;
	if (scaled == 0) {
		*word = 0;
		return 0;
	}

	/* norm sluzy tylko do znalezienia exponentu binarnego bez niszczenia scaled. */
	norm = scaled;
	while (norm >= (2 * SCALE)) {
		norm >>= 1;
		exp++;
		if (exp + FP_BIAS >= 32767)
			return -ERANGE;
	}
	while (norm < SCALE) {
		norm <<= 1;
		exp--;
		if (exp + FP_BIAS <= 0)
			return -ERANGE;
	}

	/*
	 * Mantyse liczymy z oryginalnego scaled.
	 * To jest wazne dla duzych liczb, np. 1.0e09, bo wczesne przesuwanie
	 * niszczyloby precyzje przed wpisaniem liczby do Veriloga.
	 */
	shift = 47 - exp;
	if (shift >= 0) {
		num = scaled;
		while (shift > 0) {
			if (num > (ULLONG_MAX >> 1))
				return -ERANGE;
			num <<= 1;
			shift--;
		}
		q = div_u64_rem(num, SCALE, &rem32);
		if (rem32 >= SCALE / 2)
			q++;
		mant = q;
	} else {
		shift = -shift;
		if (shift > 18)
			return -ERANGE;
		den = SCALE << shift;
		q = div_u64_rem(scaled, den, &rem32);
		if (rem32 >= den / 2)
			q++;
		mant = q;
	}

	/* Po zaokragleniu mantysa moze przeniesc sie do zakresu [2,4). */
	if (mant >= (1ULL << 48)) {
		mant >>= 1;
		exp++;
		if (exp + FP_BIAS >= 32767)
			return -ERANGE;
	}
	if (mant < (1ULL << 47))
		return -ERANGE;

	*word = ((u64)negative << 63) | (mant << 15) | (u64)(exp + FP_BIAS);
	return 0;
}

/* Formatuje calkowity wynik do 5 cyfr znaczących */
static int format_u64_sci(bool negative, u64 value, char *buf, size_t size)
{
	u64 pow10 = 1;
	u64 div = 1;
	u64 scaled;
	u64 rem64;
	u32 rem;
	int exp10 = 0;
	int i;

	if (value == 0)
		return scnprintf(buf, size, "0.0000e0\n");

	while (div64_u64(value, pow10) >= 10) {
		if (pow10 > ULLONG_MAX / 10)
			break;
		pow10 *= 10;
		exp10++;
	}

	/* Zostawiamy piec cyfr znaczacych: jedna przed kropka i cztery po kropce. */
	if (exp10 >= 4) {
		for (i = 0; i < exp10 - 4; i++)
			div *= 10;
		scaled = div64_u64_rem(value, div, &rem64);
		if (rem64 * 2 >= div)
			scaled++;
		if (scaled >= 100000) {
			scaled = 10000;
			exp10++;
		}
	} else {
		scaled = value;
		for (i = exp10; i < 4; i++)
			scaled *= 10;
		exp10 = 0;
	}

	return scnprintf(buf, size, "%s%llu.%04llue%d\n",
			 negative ? "-" : "",
			 div_u64_rem(scaled, SCALE, &rem), (u64)rem, exp10);
}

/*
 * Zamienia wynik z rejestrow gpioemu na tekst dla /proc/sykom/regoba.
 * Dla wynikow mieszczacych sie w u64 uzywa dokladniejszej sciezki calkowitej.
 */
static int decode_fp_word(u64 word, char *buf, size_t size)
{
	bool negative = (word >> 63) != 0;
	u64 mant = (word >> 15) & 0x0000ffffffffffffULL;
	int bin_exp = (int)(word & 0x7fff) - FP_BIAS - 47;
	int exp10 = 0;
	u64 digit;
	u32 frac;
	u64 scaled;

	if (word == 0 || mant == 0)
		return scnprintf(buf, size, "0.0000e0\n");

	/* Szybka sciezka: wartosc da sie policzyc jako calkowite mant << bin_exp. */
	if (bin_exp >= 0 && bin_exp < 64 && mant <= (ULLONG_MAX >> bin_exp))
		return format_u64_sci(negative, mant << bin_exp, buf, size);

	/* Sciezka ogolna utrzymuje wynik w zakresie przez przesuwanie exponentu e10. */
	scaled = mant * SCALE;
	while (bin_exp > 0) {
		if (scaled > (ULLONG_MAX >> 1)) {
			scaled = div_u64(scaled + 5, 10);
			exp10++;
			continue;
		}
		scaled <<= 1;
		bin_exp--;
		while (scaled >= 10 * SCALE) {
			scaled = div_u64(scaled + 5, 10);
			exp10++;
		}
	}
	while (bin_exp < 0) {
		scaled = div_u64(scaled + 1, 2);
		bin_exp++;
		while (scaled != 0 && scaled < SCALE) {
			scaled *= 10;
			exp10--;
		}
	}
	while (scaled >= 10 * SCALE) {
		scaled = div_u64(scaled + 5, 10);
		exp10++;
	}

	digit = div_u64_rem(scaled, SCALE, &frac);
	return scnprintf(buf, size, "%s%llu.%04llue%d\n",
			 negative ? "-" : "", digit, (u64)frac, exp10);
}

/* Wspolna obsluga zapisu argumentu 1 albo argumentu 2 z PROCFS. */
static ssize_t write_arg(struct file *file, const char __user *ubuf,
			 size_t count, loff_t *ppos, bool first_arg)
{
	char buf[USER_BUF_SIZE];
	u64 word;
	size_t len;
	int ret;

	if (*ppos > 0 || count == 0 || count >= USER_BUF_SIZE)
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	len = count;
	buf[len] = '\0';

	ret = encode_fp_text(buf, &word);
	if (ret)
		return ret;

	if (first_arg) {
		arg1_word = word;
		hw_write_word(REG_A1_HI, REG_A1_LO, word);
	} else {
		arg2_word = word;
		hw_write_word(REG_A2_HI, REG_A2_LO, word);
	}

	*ppos = count;
	return count;
}

/* Zapis do /proc/sykom/a1goba. */
static ssize_t a1_write(struct file *file, const char __user *ubuf,
			size_t count, loff_t *ppos)
{
	return write_arg(file, ubuf, count, ppos, true);
}

/* Zapis do /proc/sykom/a2goba. */
static ssize_t a2_write(struct file *file, const char __user *ubuf,
			size_t count, loff_t *ppos)
{
	return write_arg(file, ubuf, count, ppos, false);
}

/*
 * Zapis do /proc/sykom/ctgoba.
 * "1" wysyla START i czeka na koniec BUSY, "0" czysci uklad.
 */
static ssize_t ctrl_write(struct file *file, const char __user *ubuf,
			  size_t count, loff_t *ppos)
{
	char buf[USER_BUF_SIZE];
	int i;
	bool finished = false;

	if (*ppos > 0 || count == 0 || count >= USER_BUF_SIZE)
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (buf[0] == '1') {
		hw_write(REG_CTRL, CTRL_START);
		/* Polling: czekamy maksymalnie 5 sekund na status koncowy. */
		for (i = 0; i < STATUS_TIMEOUT_US; i++) {
			last_status = hw_read(REG_STATUS);
			if (last_status & (STATUS_DONE | STATUS_ZERO |
					   STATUS_UNDERFLOW | STATUS_OVERFLOW |
					   STATUS_BAD_CTRL)) {
				finished = true;
				break;
			}
			udelay(1);
		}
		if (!finished || (last_status & STATUS_BUSY))
			return -ETIMEDOUT;
		if (last_status & (STATUS_UNDERFLOW | STATUS_OVERFLOW |
				   STATUS_BAD_CTRL))
			return -EIO;
		result_word = hw_read_word(REG_RES_HI, REG_RES_LO);
	} else if (buf[0] == '0') {
		hw_write(REG_CTRL, CTRL_CLEAR);
		last_status = hw_read(REG_STATUS);
		result_word = 0;
	} else {
		return -EINVAL;
	}

	*ppos = count;
	return count;
}

/* Odczyt /proc/sykom/regoba: pobiera surowy wynik i formatuje go na tekst. */
static ssize_t result_read(struct file *file, char __user *ubuf,
			   size_t count, loff_t *ppos)
{
	char buf[USER_BUF_SIZE];
	int len;

	if (*ppos > 0)
		return 0;
	result_word = hw_read_word(REG_RES_HI, REG_RES_LO);
	len = decode_fp_word(result_word, buf, sizeof(buf));
	if (copy_to_user(ubuf, buf, min_t(size_t, count, len)))
		return -EFAULT;
	*ppos = min_t(size_t, count, len);
	return *ppos;
}

/* Odczyt /proc/sykom/stgoba: wypisuje raw i rozbite bity statusu. */
static ssize_t status_read(struct file *file, char __user *ubuf,
			   size_t count, loff_t *ppos)
{
	char buf[USER_BUF_SIZE];
	int len;

	if (*ppos > 0)
		return 0;
	last_status = hw_read(REG_STATUS);
	len = scnprintf(buf, sizeof(buf),
			"raw=0x%08x busy=%u done=%u zero=%u underflow=%u overflow=%u bad_ctrl=%u negative=%u\n",
			last_status,
			!!(last_status & STATUS_BUSY),
			!!(last_status & STATUS_DONE),
			!!(last_status & STATUS_ZERO),
			!!(last_status & STATUS_UNDERFLOW),
			!!(last_status & STATUS_OVERFLOW),
			!!(last_status & STATUS_BAD_CTRL),
			!!(last_status & STATUS_NEGATIVE));
	if (copy_to_user(ubuf, buf, min_t(size_t, count, len)))
		return -EFAULT;
	*ppos = min_t(size_t, count, len);
	return *ppos;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
#define PROC_OPS_STRUCT proc_ops
#define PROC_READ_FIELD proc_read
#define PROC_WRITE_FIELD proc_write
#else
#define PROC_OPS_STRUCT file_operations
#define PROC_READ_FIELD read
#define PROC_WRITE_FIELD write
#endif

/* Struktury proc_ops/file_operations lacza pliki PROCFS z naszymi funkcjami. */
static const struct PROC_OPS_STRUCT a1_ops = {
	.PROC_WRITE_FIELD = a1_write,
};

static const struct PROC_OPS_STRUCT a2_ops = {
	.PROC_WRITE_FIELD = a2_write,
};

static const struct PROC_OPS_STRUCT ctrl_ops = {
	.PROC_WRITE_FIELD = ctrl_write,
};

static const struct PROC_OPS_STRUCT result_ops = {
	.PROC_READ_FIELD = result_read,
};

static const struct PROC_OPS_STRUCT status_ops = {
	.PROC_READ_FIELD = status_read,
};

/* Usuwa pliki PROCFS w odwrotnej kolejnosci do tworzenia. */
static void remove_proc_entries(void)
{
	if (proc_ctrl)
		proc_remove(proc_ctrl);
	if (proc_status)
		proc_remove(proc_status);
	if (proc_res)
		proc_remove(proc_res);
	if (proc_a2)
		proc_remove(proc_a2);
	if (proc_a1)
		proc_remove(proc_a1);
	if (proc_dir)
		proc_remove(proc_dir);
}

/*
 * Funkcja wywolywana przy modprobe.
 * Mapuje MMIO, tworzy /proc/sykom i ustawia uklad w stanie czystym.
 */
static int my_init_module(void)
{
	printk(KERN_INFO "SYKOM multiplier module init\n");

	baseptr = ioremap(SYKT_GPIO_BASE_ADDR, SYKT_GPIO_SIZE);
	if (!baseptr)
		return -ENOMEM;

	proc_dir = proc_mkdir(PROC_DIR_NAME, NULL);
	if (!proc_dir)
		goto err_proc;

	proc_a1 = proc_create("a1goba", 0220, proc_dir, &a1_ops);
	proc_a2 = proc_create("a2goba", 0220, proc_dir, &a2_ops);
	proc_res = proc_create("regoba", 0440, proc_dir, &result_ops);
	proc_status = proc_create("stgoba", 0440, proc_dir, &status_ops);
	proc_ctrl = proc_create("ctgoba", 0220, proc_dir, &ctrl_ops);
	if (!proc_a1 || !proc_a2 || !proc_res || !proc_status || !proc_ctrl)
		goto err_entries;

	/* Startujemy od czystego statusu, zeby poprzedni wynik nie przeszkadzal. */
	hw_write(REG_CTRL, CTRL_CLEAR);
	last_status = hw_read(REG_STATUS);
	return 0;

err_entries:
	remove_proc_entries();
err_proc:
	iounmap(baseptr);
	return -ENOMEM;
}

/* Funkcja wywolywana przy rmmod; sprzata PROCFS, MMIO i wysyla finisher QEMU. */
static void my_cleanup_module(void)
{
	printk(KERN_INFO "SYKOM multiplier module cleanup\n");
	remove_proc_entries();
	writel(SYKT_EXIT | (SYKT_EXIT_CODE << 16), baseptr);
	iounmap(baseptr);
}

module_init(my_init_module);
module_exit(my_cleanup_module);
