#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define A1_PATH     "/proc/sykom/a1goba"
#define A2_PATH     "/proc/sykom/a2goba"
#define CTRL_PATH   "/proc/sykom/ctgoba"
#define RES_PATH    "/proc/sykom/regoba"
#define STATUS_PATH "/proc/sykom/stgoba"

#define SYKT_GPIO_BASE_ADDR 0x00100000u
#define SYKT_GPIO_SIZE      0x00002000u

#define REG_A1_LO  0x00f0u
#define REG_A1_HI  0x00f8u
#define REG_A2_LO  0x0100u
#define REG_A2_HI  0x0108u
#define REG_STATUS 0x0110u
#define REG_RES_LO 0x0118u
#define REG_RES_HI 0x0120u
#define REG_CTRL   0x0128u

#define CTRL_START 0x00000001u
#define CTRL_CLEAR 0x00000002u

#define ST_BUSY      0x00000001u
#define ST_DONE      0x00000002u
#define ST_ZERO      0x00000004u
#define ST_UNDERFLOW 0x00000008u
#define ST_OVERFLOW  0x00000010u
#define ST_BAD_CTRL  0x00000020u
#define ST_NEGATIVE  0x00000040u

#define BUF_SIZE 256

static volatile uint32_t *mmio_base;

static void print_errno(const char *what)
{
	printf("BLAD: %s: %s (errno=%d)\n", what, strerror(errno), errno);
}

static int write_text(const char *path, const char *text)
{
	int fd;
	ssize_t ret;
	size_t len = strlen(text);

	fd = open(path, O_WRONLY);
	if (fd < 0) {
		print_errno(path);
		return -1;
	}

	ret = write(fd, text, len);
	close(fd);
	if (ret != (ssize_t)len) {
		print_errno(path);
		return -1;
	}

	return 0;
}

static int read_text(const char *path, char *buf, size_t size)
{
	int fd;
	ssize_t ret;

	fd = open(path, O_RDONLY);
	if (fd < 0) {
		print_errno(path);
		return -1;
	}

	ret = read(fd, buf, size - 1);
	close(fd);
	if (ret < 0) {
		print_errno(path);
		return -1;
	}

	buf[ret] = '\0';
	return 0;
}

static uint32_t mmio_read32(unsigned int off)
{
	return mmio_base[off / 4];
}

static uint64_t mmio_read64(unsigned int hi_off, unsigned int lo_off)
{
	return ((uint64_t)mmio_read32(hi_off) << 32) | mmio_read32(lo_off);
}

static const char *bit_on(uint32_t status, uint32_t bit)
{
	return (status & bit) ? "1" : "0";
}

static void print_status_bits(uint32_t raw)
{
	printf("    raw=0x%08x busy=%s done=%s zero=%s underflow=%s overflow=%s bad_ctrl=%s negative=%s\n",
	       raw,
	       bit_on(raw, ST_BUSY),
	       bit_on(raw, ST_DONE),
	       bit_on(raw, ST_ZERO),
	       bit_on(raw, ST_UNDERFLOW),
	       bit_on(raw, ST_OVERFLOW),
	       bit_on(raw, ST_BAD_CTRL),
	       bit_on(raw, ST_NEGATIVE));
}

static int print_proc_status(const char *label)
{
	char status[BUF_SIZE];
	uint32_t raw_mmio;

	if (read_text(STATUS_PATH, status, sizeof(status)) < 0)
		return -1;

	raw_mmio = mmio_read32(REG_STATUS);
	printf("\n[%s] /proc/sykom/stgoba\n%s", label, status);
	printf("[%s] MMIO STATUS=0x%08x\n", label, raw_mmio);
	return 0;
}

static void print_word(const char *label, uint64_t word)
{
	uint32_t hi = (uint32_t)(word >> 32);
	uint32_t lo = (uint32_t)word;
	uint64_t mant = (word >> 15) & 0x0000ffffffffffffULL;
	uint32_t exp = (uint32_t)(word & 0x7fffu);
	uint32_t sign = (uint32_t)(word >> 63);

	printf("%s\n", label);
	printf("    HI=0x%08x LO=0x%08x WORD=0x%016llx\n",
	       hi, lo, (unsigned long long)word);
	printf("    sign=%u mantysa=0x%012llx exponent=0x%04x (%u), exponent_unbiased=%d\n",
	       sign,
	       (unsigned long long)mant,
	       exp,
	       exp,
	       (int)exp - 16383);
}

static void print_register_snapshot(const char *label)
{
	uint64_t a1 = mmio_read64(REG_A1_HI, REG_A1_LO);
	uint64_t a2 = mmio_read64(REG_A2_HI, REG_A2_LO);
	uint64_t res = mmio_read64(REG_RES_HI, REG_RES_LO);
	uint32_t status = mmio_read32(REG_STATUS);

	printf("\n[%s] podglad rejestrow gpioemu przez /dev/mem\n", label);
	printf("    A1_HI=0x%08x A1_LO=0x%08x\n",
	       mmio_read32(REG_A1_HI), mmio_read32(REG_A1_LO));
	printf("    A2_HI=0x%08x A2_LO=0x%08x\n",
	       mmio_read32(REG_A2_HI), mmio_read32(REG_A2_LO));
	printf("    RES_HI=0x%08x RES_LO=0x%08x\n",
	       mmio_read32(REG_RES_HI), mmio_read32(REG_RES_LO));
	printf("    CTRL offset=0x%04x START=0x%08x CLEAR=0x%08x\n",
	       REG_CTRL, CTRL_START, CTRL_CLEAR);
	print_status_bits(status);
	printf("    A1_WORD=0x%016llx A2_WORD=0x%016llx RES_WORD=0x%016llx\n",
	       (unsigned long long)a1,
	       (unsigned long long)a2,
	       (unsigned long long)res);
}

static int map_mmio(void)
{
	int fd;

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		print_errno("/dev/mem");
		return -1;
	}

	mmio_base = mmap(NULL, SYKT_GPIO_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED,
			 fd, SYKT_GPIO_BASE_ADDR);
	close(fd);
	if (mmio_base == MAP_FAILED) {
		mmio_base = NULL;
		print_errno("mmap /dev/mem");
		return -1;
	}

	return 0;
}

static int trace_main(int argc, char **argv)
{
	const char *a1_text = "3.14e4\n";
	const char *a2_text = "2.0e0\n";
	char result[BUF_SIZE];
	uint64_t a1_word;
	uint64_t a2_word;
	uint64_t res_word;

	if (argc > 1)
		a1_text = argv[1];
	if (argc > 2)
		a2_text = argv[2];

	printf("SYKOM main2: sledzenie przeplywu PROCFS -> kernel -> gpioemu.v -> PROCFS\n");
	printf("Argumenty testu: a1='%s' a2='%s'\n", a1_text, a2_text);
	printf("Wymagania: zaladowany kernel_module, aktywny gpioemu w QEMU, dostep do /dev/mem.\n");

	if (map_mmio() < 0)
		return 1;

	printf("\nKROK 0: echo \"0\" > /proc/sykom/ctgoba  (CTRL_CLEAR)\n");
	if (write_text(CTRL_PATH, "0\n") < 0)
		return 2;
	if (print_proc_status("po CLEAR") < 0)
		return 3;
	print_register_snapshot("po CLEAR");

	printf("\nKROK 1: echo \"%s\" > /proc/sykom/a1goba\n", a1_text);
	printf("    kernel: copy_from_user(), parse_sci_scaled(), encode_fp_text(), writel(ARG1_H/ARG1_L)\n");
	if (write_text(A1_PATH, a1_text) < 0)
		return 4;
	a1_word = mmio_read64(REG_A1_HI, REG_A1_LO);
	print_word("    wynik konwersji kernela dla A1", a1_word);
	if (print_proc_status("po zapisie A1") < 0)
		return 5;

	printf("\nKROK 2: echo \"%s\" > /proc/sykom/a2goba\n", a2_text);
	printf("    kernel: copy_from_user(), parse_sci_scaled(), encode_fp_text(), writel(ARG2_H/ARG2_L)\n");
	if (write_text(A2_PATH, a2_text) < 0)
		return 6;
	a2_word = mmio_read64(REG_A2_HI, REG_A2_LO);
	print_word("    wynik konwersji kernela dla A2", a2_word);
	if (print_proc_status("po zapisie A2") < 0)
		return 7;

	print_register_snapshot("przed START");

	printf("\nKROK 3: echo \"1\" > /proc/sykom/ctgoba  (CTRL_START)\n");
	printf("    kernel: writel(0x%08x, CTRL), polling STATUS, readl(RESULT_H/RESULT_L)\n",
	       CTRL_START);
	printf("    uwaga: przez zapis do ctgoba kernel czeka na koniec, wiec BUSY moze byc widoczny tylko chwilowo w Verilogu.\n");
	if (write_text(CTRL_PATH, "1\n") < 0)
		return 8;
	if (print_proc_status("po START i zakonczeniu pollingu") < 0)
		return 9;

	res_word = mmio_read64(REG_RES_HI, REG_RES_LO);
	print_word("    wynik mnozenia z gpioemu.v w rejestrach RESULT", res_word);
	print_register_snapshot("po mnozeniu");

	printf("\nKROK 4: cat /proc/sykom/regoba\n");
	printf("    kernel: readl(RESULT_H/RESULT_L), zlozenie 64 bitow, decode_fp_word()\n");
	if (read_text(RES_PATH, result, sizeof(result)) < 0)
		return 10;
	printf("    regoba: %s", result);

	munmap((void *)mmio_base, SYKT_GPIO_SIZE);
	printf("\nKoniec sledzenia. Dla danych domyslnych oczekiwany wynik dziesietny to okolo 6.2800e4.\n");
	return 0;
}

/* Drugi tryb testowy: dawny tests/main2.c.
 * Nazwy funkcji maja prefiks kpt_, zeby nie kolidowaly z pierwszą częścią testów.
 */

#define A1_PATH     "/proc/sykom/a1goba"
#define A2_PATH     "/proc/sykom/a2goba"
#define CTRL_PATH   "/proc/sykom/ctgoba"
#define RES_PATH    "/proc/sykom/regoba"
#define STATUS_PATH "/proc/sykom/stgoba"

#define SYKT_GPIO_BASE_ADDR 0x00100000u
#define SYKT_GPIO_SIZE      0x00002000u

#define REG_A1_LO  0x00f0u
#define REG_A1_HI  0x00f8u
#define REG_A2_LO  0x0100u
#define REG_A2_HI  0x0108u
#define REG_STATUS 0x0110u
#define REG_RES_LO 0x0118u
#define REG_RES_HI 0x0120u
#define REG_CTRL   0x0128u

#define CTRL_START 0x00000001u
#define CTRL_CLEAR 0x00000002u

#define ST_BUSY      0x00000001u
#define ST_DONE      0x00000002u
#define ST_ZERO      0x00000004u
#define ST_UNDERFLOW 0x00000008u
#define ST_OVERFLOW  0x00000010u
#define ST_BAD_CTRL  0x00000020u
#define ST_NEGATIVE  0x00000040u

#define BUF_SIZE 256

static volatile uint32_t *kpt_mmio_base;

static int kpt_fail(const char *name)
{
	printf("BLAD: %s (errno=%d)\n", name, errno);
	return -1;
}

static int kpt_write_text(const char *path, const char *text)
{
	int fd;
	ssize_t ret;
	size_t len = strlen(text);

	fd = open(path, O_WRONLY);
	if (fd < 0)
		return kpt_fail(path);
	ret = write(fd, text, len);
	close(fd);
	if (ret != (ssize_t)len)
		return kpt_fail(path);
	return 0;
}

static int kpt_write_text_expect_error(const char *path, const char *text)
{
	int fd;
	ssize_t ret;
	size_t len = strlen(text);

	fd = open(path, O_WRONLY);
	if (fd < 0)
		return kpt_fail(path);
	ret = write(fd, text, len);
	close(fd);
	if (ret >= 0) {
		printf("BLAD: zapis '%s' do %s powinien byc odrzucony\n", text, path);
		return -1;
	}
	printf("OK parser odrzucil '%s' dla %s errno=%d\n", text, path, errno);
	return 0;
}

static int kpt_read_text(const char *path, char *buf, size_t size)
{
	int fd;
	ssize_t ret;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return kpt_fail(path);
	ret = read(fd, buf, size - 1);
	close(fd);
	if (ret < 0)
		return kpt_fail(path);
	buf[ret] = '\0';
	return 0;
}

static uint32_t kpt_mmio_read32(unsigned int off)
{
	return kpt_mmio_base[off / 4];
}

static void kpt_mmio_write32(unsigned int off, uint32_t value)
{
	kpt_mmio_base[off / 4] = value;
}

static uint64_t kpt_mmio_read64(unsigned int hi_off, unsigned int lo_off)
{
	return ((uint64_t)kpt_mmio_read32(hi_off) << 32) | kpt_mmio_read32(lo_off);
}

static void kpt_mmio_write64(unsigned int hi_off, unsigned int lo_off, uint64_t value)
{
	kpt_mmio_write32(hi_off, (uint32_t)(value >> 32));
	kpt_mmio_write32(lo_off, (uint32_t)value);
}

static uint64_t kpt_fp_pack(unsigned int sign, uint64_t mant, unsigned int exp)
{
	return ((uint64_t)(sign != 0) << 63) | (mant << 15) | (uint64_t)(exp & 0x7fffu);
}

static int kpt_extract_raw_status(const char *status, unsigned int *raw)
{
	if (sscanf(status, "raw=0x%x", raw) != 1) {
		printf("BLAD: nie mozna sparsowac stgoba: %s", status);
		return -1;
	}
	return 0;
}

static int kpt_check_status_bits(const char *name, unsigned int expected)
{
	char status[BUF_SIZE];
	unsigned int raw;

	if (kpt_read_text(STATUS_PATH, status, sizeof(status)) < 0)
		return -1;
	if (kpt_extract_raw_status(status, &raw) < 0)
		return -1;
	printf("%s stgoba: %s", name, status);
	if (raw != expected) {
		printf("BLAD %s: raw=0x%08x expected=0x%08x\n", name, raw, expected);
		return -1;
	}
	return 0;
}

static int kpt_check_raw64(const char *name, uint64_t got, uint64_t expected)
{
	if (got != expected) {
		printf("BLAD %s: got=0x%016llx expected=0x%016llx\n",
		       name, (unsigned long long)got, (unsigned long long)expected);
		return -1;
	}
	printf("OK %s: 0x%016llx\n", name, (unsigned long long)got);
	return 0;
}

static int kpt_wait_mmio_not_busy(const char *name)
{
	uint32_t status = ST_BUSY;
	int i;

	for (i = 0; i < 5000; i++) {
		status = kpt_mmio_read32(REG_STATUS);
		if ((status & ST_BUSY) == 0)
			return 0;
		usleep(1000);
	}

	printf("BLAD %s: timeout, STATUS=0x%08x\n", name, status);
	return -1;
}

static int kpt_test_parser_to_registers(void)
{
	printf("**********TEST PARSERA I REJESTROW MMIO**********\n");
	if (kpt_write_text(CTRL_PATH, "0") < 0)
		return -1;
	if (kpt_write_text(A1_PATH, "1.0000e0\n") < 0)
		return -1;
	if (kpt_check_raw64("parser A1 1.0000e0 -> A1_HI/A1_LO",
			kpt_mmio_read64(REG_A1_HI, REG_A1_LO),
			0x4000000000003fffULL) < 0)
		return -1;
	if (kpt_write_text(A1_PATH, "-1.2500e0\n") < 0)
		return -1;
	if (kpt_check_raw64("parser A1 -1.2500e0 -> A1_HI/A1_LO",
			kpt_mmio_read64(REG_A1_HI, REG_A1_LO),
			0xd000000000003fffULL) < 0)
		return -1;
	if (kpt_write_text(A2_PATH, "2.0000e0\n") < 0)
		return -1;
	if (kpt_check_raw64("parser A2 2.0000e0 -> A2_HI/A2_LO",
			kpt_mmio_read64(REG_A2_HI, REG_A2_LO),
			0x4000000000004000ULL) < 0)
		return -1;
	if (kpt_write_text(A2_PATH, "1.0000e9\n") < 0)
		return -1;
	if (kpt_check_raw64("parser A2 1.0000e9 -> A2_HI/A2_LO",
			kpt_mmio_read64(REG_A2_HI, REG_A2_LO),
			0x773594000000401cULL) < 0)
		return -1;
	if (kpt_write_text_expect_error(A1_PATH, "1.2.3e0\n") < 0)
		return -1;
	if (kpt_write_text_expect_error(A1_PATH, "abc\n") < 0)
		return -1;
	if (kpt_write_text_expect_error(CTRL_PATH, "9\n") < 0)
		return -1;
	return 0;
}

static int kpt_test_procfs_calculation(const char *name, const char *a, const char *b,
				   const char *expected_result,
				   unsigned int expected_status)
{
	char result[BUF_SIZE];

	printf("**********TEST %s**********\n", name);
	if (kpt_write_text(CTRL_PATH, "0") < 0)
		return -1;
	if (kpt_write_text(A1_PATH, a) < 0)
		return -1;
	if (kpt_write_text(A2_PATH, b) < 0)
		return -1;
	if (kpt_write_text(CTRL_PATH, "1") < 0)
		return -1;
	if (kpt_check_status_bits(name, expected_status) < 0)
		return -1;
	if (kpt_read_text(RES_PATH, result, sizeof(result)) < 0)
		return -1;
	printf("%s regoba: %s", name, result);
	if (strcmp(result, expected_result) != 0) {
		printf("BLAD %s: expected regoba %s", name, expected_result);
		return -1;
	}
	return 0;
}

static int kpt_test_raw_statuses(void)
{
	printf("**********TEST RAW MMIO -> STGOBA**********\n");

	kpt_mmio_write32(REG_CTRL, CTRL_CLEAR);
	kpt_mmio_write64(REG_A1_HI, REG_A1_LO, kpt_fp_pack(0, 0x800000000000ULL, 32766));
	kpt_mmio_write64(REG_A2_HI, REG_A2_LO, kpt_fp_pack(0, 0x800000000000ULL, 16384));
	kpt_mmio_write32(REG_CTRL, CTRL_START);
	if (kpt_wait_mmio_not_busy("overflow przez MMIO") < 0)
		return -1;
	if (kpt_check_status_bits("overflow przez MMIO", ST_OVERFLOW) < 0)
		return -1;

	kpt_mmio_write32(REG_CTRL, CTRL_CLEAR);
	kpt_mmio_write64(REG_A1_HI, REG_A1_LO, kpt_fp_pack(0, 0x800000000000ULL, 1));
	kpt_mmio_write64(REG_A2_HI, REG_A2_LO, kpt_fp_pack(0, 0x800000000000ULL, 1));
	kpt_mmio_write32(REG_CTRL, CTRL_START);
	if (kpt_wait_mmio_not_busy("underflow przez MMIO") < 0)
		return -1;
	if (kpt_check_status_bits("underflow przez MMIO", ST_UNDERFLOW) < 0)
		return -1;

	kpt_mmio_write32(REG_CTRL, CTRL_CLEAR);
	kpt_mmio_write32(REG_CTRL, 0xdeadbeefu);
	if (kpt_check_status_bits("bad_ctrl przez MMIO", ST_BAD_CTRL) < 0)
		return -1;

	return 0;
}

static int kpt_test_accuracy_smoke(void)
{
	char result[BUF_SIZE];
	double hw;
	double ref = 1.2345 * 2.3456;
	double err;

	printf("**********TEST POPRAWNOSCI OBLICZEN**********\n");
	if (kpt_write_text(CTRL_PATH, "0") < 0)
		return -1;
	if (kpt_write_text(A1_PATH, "1.2345e0\n") < 0)
		return -1;
	if (kpt_write_text(A2_PATH, "2.3456e0\n") < 0)
		return -1;
	if (kpt_write_text(CTRL_PATH, "1") < 0)
		return -1;
	if (kpt_check_status_bits("accuracy_smoke", ST_DONE) < 0)
		return -1;
	if (kpt_read_text(RES_PATH, result, sizeof(result)) < 0)
		return -1;
	if (sscanf(result, "%le", &hw) != 1) {
		printf("BLAD: nie mozna sparsowac regoba: %s", result);
		return -1;
	}
	err = hw - ref;
	if (err < 0.0)
		err = -err;
	printf("accuracy_smoke regoba=%sreference=%.12e abs_error=%.12e\n",
	       result, ref, err);
	return 0;
}

static int kpt_map_mmio(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);

	if (fd < 0)
		return kpt_fail("/dev/mem");
	kpt_mmio_base = mmap(NULL, SYKT_GPIO_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED,
			 fd, SYKT_GPIO_BASE_ADDR);
	close(fd);
	if (kpt_mmio_base == MAP_FAILED) {
		kpt_mmio_base = NULL;
		return kpt_fail("mmap /dev/mem");
	}
	return 0;
}

static int kernel_procfs_main(void)
{
	printf("SYKOM: testy parsera, MMIO, PROCFS i statusow\n");
	printf("Wymagania: zaladowany kernel_module oraz aktywny gpioemu w QEMU.\n");

	if (kpt_map_mmio() < 0)
		return 1;
	if (kpt_test_parser_to_registers() < 0)
		return 2;
	if (kpt_test_procfs_calculation("jeden", "1.0000e0\n", "1.0000e0\n",
				    "1.0000e0\n", ST_DONE) < 0)
		return 3;
	if (kpt_test_procfs_calculation("ujemny", "-1.2500e0\n", "2.0000e0\n",
				    "-2.5000e0\n", ST_DONE | ST_NEGATIVE) < 0)
		return 4;
	if (kpt_test_procfs_calculation("zero", "0.0000e0\n", "7.0000e0\n",
				    "0.0000e0\n", ST_DONE | ST_ZERO) < 0)
		return 5;
	if (kpt_test_raw_statuses() < 0)
		return 6;
	if (kpt_test_accuracy_smoke() < 0)
		return 7;

	munmap((void *)kpt_mmio_base, SYKT_GPIO_SIZE);
	printf("Wszystkie testy kernel/Verilog/parser zakonczone powodzeniem.\n");
	return 0;
}

static void print_bad_parameter(void)
{
	printf("Zły argument wywołania\n");
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		print_bad_parameter();
		return 1;
	}

	if (strcmp(argv[1], "1") == 0)
		return trace_main(1, argv);
	if (strcmp(argv[1], "2") == 0)
		return kernel_procfs_main();

	print_bad_parameter();
	return 1;
}
