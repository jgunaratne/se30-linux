// SPDX-License-Identifier: GPL-2.0
/*
 * Unit test for Sheets's cell store (sheet.c), formula engine (eval.c),
 * and SYLK/CSV files (file.c). Runs on the build machine, with no window
 * server:
 *
 *     test/unit.sh
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../system8/apps/sheets/sheets.h"

static int failures;
static const char *doing = "";

static void fail(const char *format, ...)
{
	va_list args;

	if (++failures > 30)
		return;
	printf("FAIL sheets, %s: ", doing);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

static void check_num(const Sheet *s, int r, int c, double want)
{
	const Cell *cell = sheet_get(s, r, c);
	char ref[16];

	cell_ref_name(r, c, ref, sizeof(ref));
	if (!cell || cell->kind != CELL_NUM) {
		fail("%s expected num %.6g, got kind=%d err=%d",
		     ref, want, cell ? cell->kind : -1, cell ? cell->err : -1);
		return;
	}
	if (fabs(cell->num - want) > 1e-6 * (1.0 + fabs(want)))
		fail("%s expected %.10g, got %.10g", ref, want, cell->num);
}

static void check_disp(const Sheet *s, int r, int c, const char *want)
{
	const Cell *cell = sheet_get(s, r, c);
	char got[MAX_STR_LEN + 1], ref[16];

	cell_ref_name(r, c, ref, sizeof(ref));
	cell_format_display(cell, 0, got, sizeof(got));
	if (strcmp(got, want))
		fail("%s expected display \"%s\", got \"%s\"", ref, want, got);
}

static void check_err(const Sheet *s, int r, int c, int want_err)
{
	const Cell *cell = sheet_get(s, r, c);
	char ref[16];

	cell_ref_name(r, c, ref, sizeof(ref));
	if (!cell || cell->kind != CELL_ERR || cell->err != want_err)
		fail("%s expected err %s, got kind=%d err=%d",
		     ref, err_string(want_err), cell ? cell->kind : -1,
		     cell ? cell->err : -1);
}

static void check_invariants(const Sheet *s)
{
	char msg[160];

	if (sheet_self_check(s, msg, sizeof(msg)))
		fail("self-check: %s", msg);
}

/* ---- 1. Cell reference parsing & shifting ---- */

static void test_refs(void)
{
	int r, c, ac, ar, n;
	char buf[128];
	CellRange rng;

	doing = "refs";
	col_name(0, buf, sizeof(buf));
	if (strcmp(buf, "A")) fail("col 0 = %s", buf);
	col_name(25, buf, sizeof(buf));
	if (strcmp(buf, "Z")) fail("col 25 = %s", buf);
	col_name(26, buf, sizeof(buf));
	if (strcmp(buf, "AA")) fail("col 26 = %s", buf);
	col_name(63, buf, sizeof(buf));
	if (strcmp(buf, "BL")) fail("col 63 = %s", buf);

	n = parse_cell_ref("$BL$256", &r, &c, &ac, &ar);
	if (n != 7 || r != 255 || c != 63 || !ac || !ar)
		fail("$BL$256 parsed n=%d r=%d c=%d ac=%d ar=%d", n, r, c, ac, ar);
	n = parse_cell_ref("a1", &r, &c, &ac, &ar);
	if (n != 2 || r != 0 || c != 0 || ac || ar)
		fail("a1 parsed n=%d r=%d c=%d", n, r, c);
	if (parse_cell_ref("BM1", &r, &c, 0, 0) != 0)
		fail("BM1 should be rejected");
	if (parse_cell_ref("A0", &r, &c, 0, 0) != 0)
		fail("A0 should be rejected");
	if (parse_cell_ref("A257", &r, &c, 0, 0) != 0)
		fail("A257 should be rejected");
	if (parse_cell_ref("A1(", &r, &c, 0, 0) != 0)
		fail("A1( should be rejected");
	if (parse_cell_ref("A1B", &r, &c, 0, 0) != 0)
		fail("A1B should be rejected");

	if (!parse_range_ref(" C5 : A1 ", &rng) ||
	    rng.r0 != 0 || rng.c0 != 0 || rng.r1 != 4 || rng.c1 != 2)
		fail("range C5:A1 failed");

	formula_shift("=A1+$B1+C$2+$D$3+\"A1\"", 2, 1, buf, sizeof(buf));
	if (strcmp(buf, "=B3+$B3+D$2+$D$3+\"A1\""))
		fail("shift got \"%s\"", buf);

	formula_shift("=A1", -1, 0, buf, sizeof(buf));
	if (strcmp(buf, "=#REF!"))
		fail("shift out of bounds got \"%s\"", buf);

	/* A1 <-> R1C1 round-trip. */
	formula_a1_to_r1c1("SUM(A1:$B$2)+C3+\"R1C1\"", 2, 1, buf, sizeof(buf));
	if (strcmp(buf, "SUM(R[-2]C[-1]:R2C2)+RC[1]+\"R1C1\""))
		fail("a1_to_r1c1 got \"%s\"", buf);
	{
		char back[128];

		formula_r1c1_to_a1(buf, 2, 1, back, sizeof(back));
		if (strcmp(back, "SUM(A1:$B$2)+C3+\"R1C1\""))
			fail("r1c1_to_a1 got \"%s\"", back);
	}
}

/* ---- 2. Formula evaluation & functions ---- */

static void test_formulas(void)
{
	Sheet s;

	doing = "formulas";
	if (sheet_init(&s)) {
		fail("sheet_init failed");
		return;
	}
	/* Precedence & operators. */
	sheet_set_raw(&s, 0, 0, "=2+3*4");
	check_num(&s, 0, 0, 14.0);
	sheet_set_raw(&s, 0, 1, "=(2+3)*4");
	check_num(&s, 0, 1, 20.0);
	sheet_set_raw(&s, 0, 2, "=2^3^2");
	check_num(&s, 0, 2, 512.0);
	sheet_set_raw(&s, 0, 3, "=50%*200");
	check_num(&s, 0, 3, 100.0);
	sheet_set_raw(&s, 0, 4, "=\"Hi \"&\"Mac\"");
	check_disp(&s, 0, 4, "Hi Mac");
	sheet_set_raw(&s, 0, 5, "=10>=10");
	check_disp(&s, 0, 5, "TRUE");
	sheet_set_raw(&s, 0, 6, "=\"abc\"=\"ABC\"");
	check_disp(&s, 0, 6, "TRUE");
	sheet_set_raw(&s, 0, 7, "=5<>5");
	check_disp(&s, 0, 7, "FALSE");

	/* Data table in rows 2..6 (indices 1..5). */
	sheet_clear_all(&s);
	sheet_set_raw_norecalc(&s, 0, 0, "Item");
	sheet_set_raw_norecalc(&s, 0, 1, "Qty");
	sheet_set_raw_norecalc(&s, 0, 2, "Price");
	sheet_set_raw_norecalc(&s, 0, 3, "Total");
	sheet_set_raw_norecalc(&s, 1, 0, "Apples");
	sheet_set_raw_norecalc(&s, 1, 1, "10");
	sheet_set_raw_norecalc(&s, 1, 2, "$1.50");
	sheet_set_raw_norecalc(&s, 1, 3, "=B2*C2");
	sheet_set_raw_norecalc(&s, 2, 0, "Bananas");
	sheet_set_raw_norecalc(&s, 2, 1, "20");
	sheet_set_raw_norecalc(&s, 2, 2, "$0.75");
	sheet_set_raw_norecalc(&s, 2, 3, "=B3*C3");
	sheet_set_raw_norecalc(&s, 3, 0, "Cherries");
	sheet_set_raw_norecalc(&s, 3, 1, "5");
	sheet_set_raw_norecalc(&s, 3, 2, "$4.00");
	sheet_set_raw_norecalc(&s, 3, 3, "=B4*C4");
	sheet_set_raw_norecalc(&s, 4, 0, "Apples");
	sheet_set_raw_norecalc(&s, 4, 1, "15");
	sheet_set_raw_norecalc(&s, 4, 2, "$2.00");
	sheet_set_raw_norecalc(&s, 4, 3, "=B5*C5");
	sheet_recalc(&s);

	check_num(&s, 1, 3, 15.0);
	check_num(&s, 2, 3, 15.0);
	check_num(&s, 3, 3, 20.0);
	check_num(&s, 4, 3, 30.0);
	check_disp(&s, 1, 2, "$1.50");

	/* Aggregations. */
	sheet_set_raw(&s, 5, 3, "=SUM(D2:D5)");
	check_num(&s, 5, 3, 80.0);
	sheet_set_raw(&s, 6, 3, "=AVERAGE(D2:D5)");
	check_num(&s, 6, 3, 20.0);
	sheet_set_raw(&s, 7, 3, "=MIN(D2:D5)");
	check_num(&s, 7, 3, 15.0);
	sheet_set_raw(&s, 8, 3, "=MAX(D2:D5)");
	check_num(&s, 8, 3, 30.0);
	sheet_set_raw(&s, 9, 3, "=COUNT(A1:D5)");
	check_num(&s, 9, 3, 12.0);
	sheet_set_raw(&s, 10, 3, "=COUNTA(A1:D5)");
	check_num(&s, 10, 3, 20.0);
	sheet_set_raw(&s, 11, 3, "=MEDIAN(D2:D5)");
	check_num(&s, 11, 3, 17.5);
	sheet_set_raw(&s, 12, 3, "=STDEV(B2:B5)");
	check_num(&s, 12, 3, sqrt(((10 - 12.5) * (10 - 12.5) +
				   (20 - 12.5) * (20 - 12.5) +
				   (5 - 12.5) * (5 - 12.5) +
				   (15 - 12.5) * (15 - 12.5)) / 3.0));
	sheet_set_raw(&s, 13, 3, "=SUMIF(A2:A5, \"Apples\", D2:D5)");
	check_num(&s, 13, 3, 45.0);
	sheet_set_raw(&s, 14, 3, "=COUNTIF(B2:B5, \">=15\")");
	check_num(&s, 14, 3, 2.0);
	sheet_set_raw(&s, 15, 3, "=PRODUCT(B2, B4)");
	check_num(&s, 15, 3, 50.0);
	sheet_set_raw(&s, 16, 3, "=COUNTBLANK(E1:E5)");
	check_num(&s, 16, 3, 5.0);

	/* Lookups. */
	sheet_set_raw(&s, 17, 0, "=VLOOKUP(\"Cherries\", A2:D5, 4, FALSE)");
	check_num(&s, 17, 0, 20.0);
	sheet_set_raw(&s, 17, 1, "=VLOOKUP(\"Missing\", A2:D5, 4, FALSE)");
	check_err(&s, 17, 1, ERR_NA);
	sheet_set_raw(&s, 17, 2, "=INDEX(A2:D5, 2, 1)");
	check_disp(&s, 17, 2, "Bananas");
	sheet_set_raw(&s, 17, 3, "=MATCH(\"Cherries\", A2:A5, 0)");
	check_num(&s, 17, 3, 3.0);

	/* Logic, short-circuit IF, IFERROR. */
	sheet_set_raw(&s, 18, 0, "=IF(0=0, 42, 1/0)");
	check_num(&s, 18, 0, 42.0);
	sheet_set_raw(&s, 18, 1, "=IF(1=2, 1/0, \"safe\")");
	check_disp(&s, 18, 1, "safe");
	sheet_set_raw(&s, 18, 2, "=IFERROR(1/0, 99)");
	check_num(&s, 18, 2, 99.0);
	sheet_set_raw(&s, 18, 3, "=AND(TRUE, 5>3, NOT(FALSE))");
	check_disp(&s, 18, 3, "TRUE");
	sheet_set_raw(&s, 18, 4, "=OR(FALSE, ISBLANK(Z99))");
	check_disp(&s, 18, 4, "TRUE");
	sheet_set_raw(&s, 18, 5, "=ISNUMBER(B2)");
	check_disp(&s, 18, 5, "TRUE");
	sheet_set_raw(&s, 18, 6, "=ISTEXT(A2)");
	check_disp(&s, 18, 6, "TRUE");
	sheet_set_raw(&s, 18, 7, "=ISERROR(1/0)");
	check_disp(&s, 18, 7, "TRUE");

	/* Math & text functions. */
	sheet_set_raw(&s, 19, 0, "=ROUND(3.14159, 2)");
	check_num(&s, 19, 0, 3.14);
	sheet_set_raw(&s, 19, 1, "=SQRT(81)+ABS(-7)+MOD(17, 5)");
	check_num(&s, 19, 1, 18.0);
	sheet_set_raw(&s, 19, 2, "=LOG(8, 2)+LOG10(1000)+FLOOR(2.9)+CEIL(2.1)");
	check_num(&s, 19, 2, 11.0);
	sheet_set_raw(&s, 19, 3, "=UPPER(TRIM(\"  hello   mac  \"))");
	check_disp(&s, 19, 3, "HELLO MAC");
	sheet_set_raw(&s, 19, 4, "=LEFT(\"System 8\", 6)&\"-\"&RIGHT(\"System 8\", 1)");
	check_disp(&s, 19, 4, "System-8");
	sheet_set_raw(&s, 19, 5, "=MID(\"Macintosh\", 4, 3)");
	check_disp(&s, 19, 5, "int");
	sheet_set_raw(&s, 19, 6, "=LEN(\"SE/30\")+VALUE(\"10\")");
	check_num(&s, 19, 6, 15.0);
	sheet_set_raw(&s, 19, 7, "=CONCAT(A2, \":\", B2)");
	check_disp(&s, 19, 7, "Apples:10");

	/* Errors & cycle detection. */
	sheet_set_raw(&s, 20, 0, "=1/0");
	check_err(&s, 20, 0, ERR_DIV0);
	sheet_set_raw(&s, 20, 1, "=SQRT(-4)");
	check_err(&s, 20, 1, ERR_NUM);
	sheet_set_raw(&s, 20, 2, "=NO_SUCH_FN(1)");
	check_err(&s, 20, 2, ERR_NAME);
	sheet_set_raw(&s, 20, 3, "=1+");
	check_err(&s, 20, 3, ERR_SYNTAX);
	sheet_set_raw(&s, 21, 0, "=B22");
	sheet_set_raw(&s, 21, 1, "=A22");
	check_err(&s, 21, 0, ERR_CIRC);
	check_err(&s, 21, 1, ERR_CIRC);
	/* Downstream recalculates when upstream changes. */
	sheet_set_raw(&s, 1, 1, "100");
	check_num(&s, 1, 3, 150.0);
	check_num(&s, 5, 3, 215.0);

	check_invariants(&s);
	sheet_free(&s);
}

/* ---- 3. Structural ops, fill, sort, clipboard ---- */

static void test_operations(void)
{
	Sheet s;
	SheetClip clip = { 0 };
	char *tsv = 0;

	doing = "operations";
	sheet_init(&s);
	sheet_set_raw_norecalc(&s, 0, 0, "10");
	sheet_set_raw_norecalc(&s, 1, 0, "20");
	sheet_set_raw_norecalc(&s, 2, 0, "30");
	sheet_set_raw_norecalc(&s, 3, 0, "=SUM(A1:A3)");
	sheet_set_raw_norecalc(&s, 0, 1, "=A1*$A$1");
	sheet_recalc(&s);

	/* Fill down B1:B3 -> B2 should be =A2*$A$1, B3 = =A3*$A$1. */
	{
		CellRange r = { 0, 1, 2, 1 };

		sheet_fill_down(&s, r);
	}
	check_num(&s, 0, 1, 100.0);
	check_num(&s, 1, 1, 200.0);
	check_num(&s, 2, 1, 300.0);
	if (strcmp(sheet_get(&s, 2, 1)->raw, "=A3*$A$1"))
		fail("fill down formula = %s", sheet_get(&s, 2, 1)->raw);

	/* Insert row at index 1 (row 2): A4 SUM(A1:A3) -> A5 SUM(A1:A4). */
	sheet_insert_row(&s, 1);
	if (strcmp(sheet_get(&s, 4, 0)->raw, "=SUM(A1:A4)"))
		fail("insert row SUM = %s", sheet_get(&s, 4, 0)->raw);
	sheet_set_raw(&s, 1, 0, "5");
	check_num(&s, 4, 0, 65.0);

	/* Delete row at index 1: SUM(A1:A4) shrinks back to SUM(A1:A3). */
	sheet_delete_row(&s, 1);
	if (strcmp(sheet_get(&s, 3, 0)->raw, "=SUM(A1:A3)"))
		fail("delete row SUM = %s", sheet_get(&s, 3, 0)->raw);
	check_num(&s, 3, 0, 60.0);

	/* Deleting a singly-referenced cell produces #REF!. */
	sheet_set_raw(&s, 5, 0, "=A2+1");
	sheet_delete_row(&s, 1);
	check_err(&s, 4, 0, ERR_REF);

	/* Sort descending on column A. */
	sheet_clear_all(&s);
	sheet_set_raw_norecalc(&s, 0, 0, "20");
	sheet_set_raw_norecalc(&s, 0, 1, "Mid");
	sheet_set_raw_norecalc(&s, 1, 0, "5");
	sheet_set_raw_norecalc(&s, 1, 1, "Low");
	sheet_set_raw_norecalc(&s, 2, 0, "50");
	sheet_set_raw_norecalc(&s, 2, 1, "High");
	sheet_recalc(&s);
	{
		CellRange r = { 0, 0, 2, 1 };

		sheet_sort_range(&s, r, 0, 0);
	}
	check_num(&s, 0, 0, 50.0);
	check_disp(&s, 0, 1, "High");
	check_num(&s, 2, 0, 5.0);
	check_disp(&s, 2, 1, "Low");

	/* Copy & paste with relative reference shift. */
	sheet_set_raw(&s, 0, 2, "=A1*2");
	{
		CellRange r = { 0, 2, 0, 2 };

		sheet_clip_copy(&s, r, &clip, &tsv);
	}
	if (!tsv || strcmp(tsv, "100"))
		fail("clip tsv = %s", tsv ? tsv : "null");
	sheet_clip_paste(&s, 2, 2, &clip);
	if (strcmp(sheet_get(&s, 2, 2)->raw, "=A3*2"))
		fail("pasted formula = %s", sheet_get(&s, 2, 2)->raw);
	check_num(&s, 2, 2, 10.0);
	free(tsv);
	sheet_clip_free(&clip);

	/* Find wraps around case-insensitively. */
	{
		int fr = -1, fc = -1;

		if (!sheet_find(&s, "high", 2, 2, &fr, &fc) || fr != 0 || fc != 1)
			fail("find wrap got (%d,%d)", fr, fc);
	}

	check_invariants(&s);
	sheet_free(&s);
}

/* ---- 4. Number formatting ---- */

static void test_formatting(void)
{
	char buf[64];
	CellFmt f = default_fmt;

	doing = "formatting";
	f.num_fmt = NFMT_CURRENCY;
	f.decimals = 2;
	format_number(-12345.6, f, buf, sizeof(buf));
	if (strcmp(buf, "-$12,345.60")) fail("currency = %s", buf);

	f.num_fmt = NFMT_PERCENT;
	f.decimals = 1;
	format_number(0.125, f, buf, sizeof(buf));
	if (strcmp(buf, "12.5%")) fail("percent = %s", buf);

	f.num_fmt = NFMT_COMMA;
	f.decimals = 0;
	format_number(1000000.0, f, buf, sizeof(buf));
	if (strcmp(buf, "1,000,000")) fail("comma = %s", buf);

	f.num_fmt = NFMT_GENERAL;
	format_number(-0.0, f, buf, sizeof(buf));
	if (strcmp(buf, "0")) fail("neg zero = %s", buf);
}

/* ---- 5. SYLK & CSV round-trip and fuzz resilience ---- */

static void test_files(void)
{
	Sheet a, b;
	char tmpl[] = "/tmp/sheets_test_XXXXXX";
	int fd;
	FILE *f;
	char *data;
	long len;
	CellFmt fmt;

	doing = "files";
	sheet_init(&a);
	sheet_init(&b);
	a.col_w[0] = 108;	/* 18 chars * 6 px */
	a.col_w[2] = 90;	/* 15 chars * 6 px */
	sheet_set_raw_norecalc(&a, 0, 0, "Quarter; \"Q1\"");
	sheet_set_raw_norecalc(&a, 0, 1, "1250.5");
	sheet_set_raw_norecalc(&a, 0, 2, "=B1*0.1");
	sheet_set_raw_norecalc(&a, 1, 0, "'007");
	sheet_set_raw_norecalc(&a, 1, 1, "TRUE");
	sheet_set_raw_norecalc(&a, 1, 2, "=SUM(B1:$B$1)+LEN(\"a;b\")");
	fmt = default_fmt;
	fmt.num_fmt = NFMT_CURRENCY;
	fmt.decimals = 2;
	fmt.align = HALIGN_RIGHT;
	fmt.style = S8_BOLD | S8_ITALIC;
	sheet_set_fmt(&a, 0, 1, fmt);
	sheet_recalc(&a);

	fd = mkstemp(tmpl);
	if (fd < 0) {
		fail("mkstemp failed");
		sheet_free(&a);
		sheet_free(&b);
		return;
	}
	close(fd);
	if (sylk_write(tmpl, &a))
		fail("sylk_write failed");
	f = fopen(tmpl, "rb");
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	data = malloc((size_t)len + 1);
	if ((long)fread(data, 1, (size_t)len, f) != len)
		fail("readback short");
	data[len] = 0;
	fclose(f);

	if (sylk_read(data, (int)len, &b))
		fail("sylk_read failed");
	if (b.col_w[0] != 108 || b.col_w[2] != 90)
		fail("col_w lost: %d, %d", b.col_w[0], b.col_w[2]);
	check_disp(&b, 0, 0, "Quarter; \"Q1\"");
	check_disp(&b, 0, 1, "$1,250.50");
	check_num(&b, 0, 2, 125.05);
	check_disp(&b, 1, 0, "007");
	if (sheet_get(&b, 1, 0)->kind != CELL_TEXT)
		fail("'007 did not stay text");
	check_disp(&b, 1, 1, "TRUE");
	check_num(&b, 1, 2, 1253.5);
	if (!fmt_same(sheet_get(&b, 0, 1)->fmt, fmt))
		fail("cell format did not round-trip");
	check_invariants(&b);
	free(data);

	/* External SYLK with CRLF, sticky Y/X, unknown records. */
	{
		const char *ext =
			"ID;PXL\r\n"
			"O;L;D;V0;K47;G100 0.001\r\n"
			"F;W1 2 14\r\n"
			"C;Y1;X1;K10\r\n"
			"C;X2;K20\r\n"
			"C;X3;K30;ERC[-2]+RC[-1]\r\n"
			"C;Y999;X999;K1\r\n"
			"E\r\n";

		if (sylk_read(ext, (int)strlen(ext), &b))
			fail("external sylk_read failed");
		check_num(&b, 0, 0, 10.0);
		check_num(&b, 0, 1, 20.0);
		check_num(&b, 0, 2, 30.0);
		if (b.col_w[0] != 84 || b.col_w[1] != 84)
			fail("external F;W failed");
	}

	/* CSV round-trip. */
	if (csv_write(tmpl, &a))
		fail("csv_write failed");
	f = fopen(tmpl, "rb");
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	data = malloc((size_t)len + 1);
	if ((long)fread(data, 1, (size_t)len, f) != len)
		fail("csv readback short");
	data[len] = 0;
	fclose(f);
	if (csv_read(data, (int)len, &b))
		fail("csv_read failed");
	check_disp(&b, 0, 0, "Quarter; \"Q1\"");
	check_num(&b, 0, 1, 1250.5);
	check_num(&b, 0, 2, 125.05);
	free(data);

	/* Malformed SYLK / CSV fuzz inputs must not crash or leak. */
	{
		static const char *const junk[] = {
			"", "not sylk", "ID;", "ID;P\nC;Y-5;X0;E(((\n",
			"ID;P\nF;Y1;X1;FZZZ;SDDD\nC;K\"unclosed\n",
			"ID;P\nC;Y1;X1;ER[99999]C[-99999]+R0C0\n",
			"\"unclosed,quote\r\n1,2,3\n",
			"\xEF\xBB\xBF\"a\"\"b\",=1/0,42\n",
		};
		unsigned i;

		for (i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
			sylk_read(junk[i], (int)strlen(junk[i]), &b);
			csv_read(junk[i], (int)strlen(junk[i]), &b);
		}
	}

	unlink(tmpl);
	sheet_free(&a);
	sheet_free(&b);
}

/* ---- 6. Randomized hash & recalc stress test ---- */

static unsigned seed = 424242;

static int pick(int below)
{
	seed = seed * 1103515245u + 12345u;
	return (int)((seed >> 8) % (unsigned)below);
}

static void test_stress(void)
{
	Sheet s;
	int step;

	doing = "stress";
	sheet_init(&s);
	for (step = 0; step < 600; step++) {
		int r = pick(24), c = pick(12);
		int op = pick(7);
		char buf[48];

		if (op == 0) {
			snprintf(buf, sizeof(buf), "%d", pick(200) - 50);
			sheet_set_raw(&s, r, c, buf);
		} else if (op == 1) {
			char ref[10];

			cell_ref_name(pick(24), pick(12), ref, sizeof(ref));
			snprintf(buf, sizeof(buf), "=%s+%d", ref, pick(10));
			sheet_set_raw(&s, r, c, buf);
		} else if (op == 2) {
			sheet_set_raw(&s, r, c, 0);
		} else if (op == 3) {
			CellFmt f = default_fmt;

			f.num_fmt = (uint8_t)pick(6);
			f.style = (uint8_t)(pick(4) & (S8_BOLD | S8_ITALIC));
			sheet_set_fmt(&s, r, c, f);
		} else if (op == 4) {
			CellRange rng = { r, c, r + pick(3), c + pick(2) };

			if (rng.r1 >= SHEET_ROWS) rng.r1 = SHEET_ROWS - 1;
			if (rng.c1 >= SHEET_COLS) rng.c1 = SHEET_COLS - 1;
			sheet_clear_range(&s, rng, pick(2));
		} else if (op == 5) {
			if (pick(2))
				sheet_insert_row(&s, pick(12));
			else
				sheet_delete_row(&s, pick(12));
		} else {
			if (pick(2))
				sheet_insert_col(&s, pick(8));
			else
				sheet_delete_col(&s, pick(8));
		}
		if (step % 25 == 0)
			check_invariants(&s);
	}
	check_invariants(&s);
	sheet_free(&s);
}

int main(void)
{
	test_refs();
	test_formulas();
	test_operations();
	test_formatting();
	test_files();
	test_stress();
	if (failures) {
		printf("FAIL sheets: %d failure(s)\n", failures);
		return 1;
	}
	printf("PASS sheets\n");
	return 0;
}
