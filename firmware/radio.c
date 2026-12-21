/*
 * DV4mini radio: ADF7021 per-mode set-up (rf_plan.h, derived from the
 * datasheet by tools/rfplan.py) and the SPI0 slave data path.
 *
 * Fixed words, ADF7021 datasheet Rev. D:
 *   R1 0x00575041  R counter 4 (PFD 3.6864 MHz), CP 1.5 mA, XOSC on,
 *                  internal-inductor VCO, VCO_BIAS 10, RF divide-by-2:
 *                  what stock V01.77 writes at runtime (and MMDVM_HS).
 *                  The board's loop filter is sized for it: R 1 with
 *                  2.1 mA cost 18 dB of received signal.
 *   R5 0x000024F5  IF filter divider 295 (XTAL/295 = 50 kHz), coarse cal.
 *   R9 0x100231E9  AGC auto (thresholds 30/70), mixer high linearity.
 *   R15 0x000E000F CLK mux 7 (TxRxCLK on CLKOUT): SPI mode with R0 DB28.
 * R0: UART/SPI mode, MUXOUT digital lock detect (on PA06), TR bit, LO =
 * RF - 100 kHz in receive (datasheet: IF 100 kHz, LO below the channel).
 * R2 (transmit): PA ramp 7 (4 codes/bit, slowest, least splatter), PA
 * bias 9 uA (the recommended default), deviation from dev_hz.
 *
 * Copyright (C) 2026 MW0MWZ
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "uc3b.h"
#include "system.h"
#include "adf7021.h"
#include "radio.h"

extern char _evba[];
extern char _irq_spi0[];

/* ---------------------------------------------------------------- SPI0 */

#define SPI0_BASE     0xFFFF2400u
#define SPI_CR        REG32(SPI0_BASE + 0x00)
#define SPI_MR        REG32(SPI0_BASE + 0x04)
#define SPI_RDR       REG32(SPI0_BASE + 0x08)
#define SPI_TDR       REG32(SPI0_BASE + 0x0C)
#define SPI_SR        REG32(SPI0_BASE + 0x10)
#define SPI_IER       REG32(SPI0_BASE + 0x14)
#define SPI_IDR       REG32(SPI0_BASE + 0x18)
#define SPI_CSR0      REG32(SPI0_BASE + 0x30)

#define SPI_CR_SPIEN   (1u << 0)
#define SPI_CR_SWRST   (1u << 7)
#define SPI_MR_MODFDIS (1u << 4)
#define SPI_SR_RDRF    (1u << 0)
#define SPI_SR_OVRES   (1u << 3)
#define SPI_CSR_CPOL   (1u << 0)
#define SPI_CSR_NCPHA  (1u << 1)

#define PIN_NPCS0 16                 /* function A; tied low on the board */
#define PIN_SCK   17                 /* function C, from ADF7021 CLKOUT */
#define PIN_MISO  28                 /* function C, to ADF7021 TxRxCLK */
#define PIN_MOSI  29                 /* function C, from ADF7021 TxRxDATA */
#define PIN_MUX   6                  /* ADF7021 MUXOUT */
#define FUNC_C    ((1u << PIN_SCK) | (1u << PIN_MISO) | (1u << PIN_MOSI))

/* Rings: indices wrap by compare, never by mask (see project notes on
 * GCC 4.4.7 AVR32 and narrow-index masks). */
#define RX_RING 512u
#define TX_RING 1536u

static uint8_t rx_buf[RX_RING];
static volatile uint32_t rx_head, rx_tail;
static uint8_t tx_buf[TX_RING];
static volatile uint32_t tx_head, tx_tail;
static volatile uint8_t  tx_on;
static volatile uint32_t tx_idle;            /* idle bytes sent in a row */
static volatile uint32_t st_rx, st_drop, st_tx, st_under, st_ovr, st_late;

/* Rx<->Tx switch timed to the data clock (datasheet Figures 6 and 7):
 * the R0 word is shifted in during one byte, and latched in the next
 * byte's interrupt, after the CLKOUT falling edge that starts the byte:
 *   Rx->Tx: 5 ns < t11 < 1/4 bit after the falling edge; the first bit
 *           fetched is then a symbol MSB, so 4FSK dibits stay aligned to
 *           our bytes (bits 7-6, 5-4, ...).
 *   Tx->Rx: t14 > 1/4 bit after the falling edge and t15 > 1/4 bit
 *           before the next rising edge: latch at 3/8 bit. */
enum { SW_NONE, SW_SHIFT, SW_LATCH };
static volatile uint8_t  sw_req;
static volatile uint8_t  sw_to_tx;
static uint32_t sw_word;
static uint32_t sw_bit_cycles;              /* CPU cycles per data bit */
static volatile uint32_t sw_shift_cyc;
/* Per direction (0 Tx->Rx, 1 Rx->Tx): CLKOUT level at entry, cycles to
 * the falling edge, and the edges seen (cycles from entry, bit 0 = new
 * level). Diagnostics for the datasheet timing. */
#define SW_EDGES 6
static volatile uint32_t sw_entry_lvl[2], sw_wait[2], sw_edge[2][SW_EDGES];

enum { ST_OFF, ST_RX, ST_TX };
static uint8_t state;
static uint32_t rx_r0;
static uint32_t tx_r2;
static uint32_t rx_r1, tx_r1;
static uint32_t cur_bitrate;
static uint32_t cur_r3;

#define PIN_SCK_MASK (1u << 17)

static void sw_latch(void)
{
	uint32_t t0 = cpu_count(), bit = sw_bit_cycles, t, at = 0;
	uint32_t lvl, now, k = 0, dir = sw_to_tx ? 1u : 0u;
	uint8_t phase = 0;                  /* 0 wait fall, 1 wait 3/8, 2 done */

	/* RDRF came on the 8th rising edge: CLKOUT is high for half a bit,
	 * then falls at the byte boundary. */
	lvl = GPIO_PVR(0) & PIN_SCK_MASK;
	if (!lvl)
		st_late++;                  /* already low: latency too long */
	sw_entry_lvl[dir] = lvl ? 1u : 0u;
	for (;;) {
		now = GPIO_PVR(0) & PIN_SCK_MASK;
		t = cpu_count() - t0;
		if (now != lvl) {
			if (k < SW_EDGES)
				sw_edge[dir][k++] = (t & ~1u) | (now ? 1u : 0u);
			lvl = now;
		}
		if (phase == 0 && (!now || t >= bit)) {
			sw_wait[dir] = t;
			if (sw_to_tx) {
				adf_latch();        /* t11: within 1/4 bit of the fall */
				phase = 2;
			} else {
				at = t + (bit * 3u) / 8u;   /* t14, t15 */
				phase = 1;
			}
		} else if (phase == 1 && t >= at) {
			adf_latch();
			phase = 2;
		}
		if (phase == 2)
			break;
	}
	while (k < SW_EDGES)
		sw_edge[dir][k++] = 0;
	tx_on = sw_to_tx;
	tx_idle = 0;
	sw_req = SW_NONE;
}

void spi0_isr(void)
{
	uint32_t sr = SPI_SR;               /* reading SR clears OVRES */
	uint8_t b;

	if (sr & SPI_SR_OVRES)
		st_ovr++;
	if (!(sr & SPI_SR_RDRF))
		return;
	b = (uint8_t)SPI_RDR;
	if (sw_req == SW_LATCH)
		sw_latch();
	else if (sw_req == SW_SHIFT) {
		uint32_t t0 = cpu_count();
		adf_shift(sw_word);
		sw_shift_cyc = cpu_count() - t0;
		sw_req = SW_LATCH;
	}
	if (tx_on) {
		uint32_t t = tx_tail;
		if (t != tx_head) {
			SPI_TDR = tx_buf[t];
			tx_tail = (t + 1u == TX_RING) ? 0u : t + 1u;
			tx_idle = 0;
			st_tx++;
		} else {
			SPI_TDR = 0x00;
			if (tx_idle++ == 0)
				st_under++;
		}
	} else {
		uint32_t h = rx_head, n = (h + 1u == RX_RING) ? 0u : h + 1u;
		if (n != rx_tail) {
			rx_buf[h] = b;
			rx_head = n;
			st_rx++;
		} else {
			st_drop++;
		}
	}
}

static void spi_stop(void)
{
	SPI_IDR = 0xFFFFFFFFu;
	(void)SPI_RDR;
	SPI_CR = SPI_CR_SWRST;              /* errata: disable does not work */
}

static void spi_start(void)
{
	spi_stop();
	SPI_MR = 0x000F0000u | SPI_MR_MODFDIS;          /* slave */
	SPI_CSR0 = SPI_CSR_NCPHA;                       /* mode 0, 8 bits */
	/* Errata: false RXREADY in slave mode when enabling. */
	SPI_CR = SPI_CR_SPIEN;
	SPI_CSR0 = SPI_CSR_NCPHA | SPI_CSR_CPOL;
	SPI_CSR0 = SPI_CSR_NCPHA;
	(void)SPI_RDR;
	(void)SPI_SR;
	SPI_TDR = 0x00;
	INTC_IPR(IRQ_GROUP_SPI0) = INTC_INTLEVEL(1) |
				   (uint32_t)(_irq_spi0 - _evba);
	SPI_IER = SPI_SR_RDRF;
}

/* Hand R0 to the interrupt and wait for the latch (two bytes). The ADF
 * bus is the interrupt's until then: nothing else may use it. */
static int sw_r0(uint32_t word, int to_tx)
{
	uint32_t t0 = millis();

	sw_word = word;
	sw_to_tx = (uint8_t)to_tx;
	sw_req = SW_SHIFT;
	while (sw_req != SW_NONE) {
		if (millis() - t0 > 20u) {  /* no data clock: latch now */
			cpu_irq_disable();
			if (sw_req == SW_SHIFT)
				adf_shift(word);
			adf_latch();
			tx_on = (uint8_t)to_tx;
			sw_req = SW_NONE;
			st_late++;
			cpu_irq_enable();
			return 0;
		}
	}
	return 1;
}

/* ---------------------------------------------------------------- ADF */

#define XTAL_HZ        14745600u
#define PFD_HALF       (XTAL_HZ / 8u)   /* stock: R = 4, PFD 3.6864 MHz, RF/2 */
#define IF_HZ          100000u
#define VCO_MIN_HZ     431000000u    /* RF range, Table 1 / Table 9 */
#define VCO_MAX_HZ     475000000u
/* The range applies to the VCO: the LO in receive (100 kHz under the
 * channel), the RF in transmit. Measured on the stick (2026-12-10, DMR
 * receive, PLL lock over 30 s): LO 430.900 MHz unlocked 5 of 15
 * samples, LO 431.000 MHz 4 of 15, LO 431.100 MHz and above 15 of 15.
 * So the VCO is kept at 431.100 MHz or more, 100 kHz inside the
 * datasheet's edge: receive channels from 431.200 MHz, transmit from
 * 431.100 MHz. Checked on the frequency actually tuned, offsets
 * included. */
#ifdef DV4MINI_VHF
/* 2 m board (VHF=1): the stock V01.77 firmware tunes 144-148 MHz with
 * R1 0x021F5041 (external-inductor VCO, VCO_BIAS 3, RF divide-by-2, the
 * same R 4 / PFD and the same N/FRAC formula as UHF), and the LO 100 kHz
 * under the channel. Channels 144.000-148.000 MHz, as stock and MMDVM_HS
 * (VHF1); the LO may sit 100 kHz under 144 MHz, as in stock. */
#undef VCO_MIN_HZ
#undef VCO_MAX_HZ
#define VCO_MIN_HZ     143900000u
#define VCO_MAX_HZ     148000000u
#define TX_MIN_HZ      144000000u
#define LO_MIN_HZ      VCO_MIN_HZ
#else
#define TX_MIN_HZ      431100000u
#define LO_MIN_HZ      TX_MIN_HZ
#endif
#define VCO_ADJ_HZ     450000000u    /* Table 9: VCO_ADJUST 11 from here */

#define R0_UART_SPI    (1u << 28)
#define R0_RX          (1u << 27)
#define R0_MUX_LOCK    (2u << 29)

#define R1_UHF         0x00575041u   /* stock V01.77 / MMDVM_HS: R 4, CP 1.5 mA, VCO_BIAS 10 */
#define R1_VHF         0x021F5041u   /* stock V01.77, 144-148 MHz: R 4, CP 1.5 mA, ext. inductor, VCO_BIAS 3 */
#define R1_VCO_ADJ_HI  (3u << 23)    /* VCO_ADJUST 11: 450-470 MHz */
#define R5_IF_CAL      0x000024F5u
/* R9: automatic AGC with the mixer in enhanced linearity (datasheet
 * Table 14 "Enhanced Linearity High Gain": LNA_MODE 0, MIXER_LINEARITY
 * 1; the AGC sets LNA and filter gain). Thresholds at the defaults 30/70.
 * User's choice (2026-12-10): the low gain manual mode lost about 13 dB
 * of sensitivity (one DMR over 4.8% BER, signal <10 dB over idle). */
#define R9_AGC         (9u | 30u << 4 | 70u << 11 | 0u << 18 | \
			1u << 28)                   /* 0x100231E9: auto AGC, mixer high linearity */
#define R10_AFC_ENABLE (1u << 4)
#define R15_SPI        0x000E000Fu

#define R2_PA_ENABLE   (1u << 7)
#define R2_RAMP_SLOW   (7u << 8)
#define R2_BIAS_9UA    (2u << 11)

/* R1 for the VCO frequency (the LO in receive, the RF in transmit). */
static uint32_t r1_for(uint32_t vco_hz)
{
#ifdef DV4MINI_VHF
	(void)vco_hz;
	return R1_VHF;
#else
	return R1_UHF | (vco_hz >= VCO_ADJ_HZ ? R1_VCO_ADJ_HI : 0u);
#endif
}

#ifdef DV4MINI_VHF
/* Satellite sub-band 145.8-146.0 MHz, refused as MMDVM_HS does (IO.h
 * BAN1). */
#define SAT_MIN_HZ     145800000u
#define SAT_MAX_HZ     146000000u
#else
/* Satellite sub-band 435-438 MHz (ISS etc.), refused as MMDVM_HS does
 * (IO.h BAN2). The 2 m board is the VHF=1 build. */
#define SAT_MIN_HZ     435000000u
#define SAT_MAX_HZ     438000000u
#endif
/* 450 MHz is the highest 70 cm frequency any country allocates to
 * amateurs: receive and transmit channels above it are refused, although
 * the chip tunes to 471.86 MHz. The Japan build (JAPAN=1) stops at
 * 440 MHz, the top of its 430-440 MHz allocation. */
#if defined(DV4MINI_VHF)
#define BAND_MAX_HZ    148000000u
#elif defined(DV4MINI_JAPAN)
#define BAND_MAX_HZ    440000000u
#else
#define BAND_MAX_HZ    450000000u
#endif

int radio_r0(uint32_t hz, int rx, uint32_t *word)
{
	uint32_t lo = rx ? hz - IF_HZ : hz, n, rem, frac;

	if (hz >= SAT_MIN_HZ && hz <= SAT_MAX_HZ)
		return 0;
	if (hz > BAND_MAX_HZ)
		return 0;

	if (rx ? (lo < LO_MIN_HZ || lo > VCO_MAX_HZ)
	       : (hz < TX_MIN_HZ || hz > VCO_MAX_HZ))
		return 0;
	n = lo / PFD_HALF;
	rem = lo % PFD_HALF;
	frac = (uint32_t)((((uint64_t)rem << 15) + PFD_HALF / 2u) / PFD_HALF);
	if (frac >= 32768u) {
		frac -= 32768u;
		n++;
	}
	/* INTEGER_N is R0 DB19:26 (8 bits): at PFD/2 = 1.8432 MHz that caps
	 * the VCO at 471.86 MHz, under the datasheet's 475 MHz. */
	if (n > 255u)
		return 0;
	*word = R0_MUX_LOCK | R0_UART_SPI | (rx ? R0_RX : 0u) |
		(n << 19) | (frac << 4);
	return 1;
}

static void ring_reset(void)
{
	cpu_irq_disable();
	rx_head = rx_tail = 0;
	tx_head = tx_tail = 0;
	tx_idle = 0;
	cpu_irq_enable();
}

void radio_init(void)
{
	adf_pins_init();
	GPIO_ODERC(0) = 1u << PIN_MUX;
	GPIO_GPERS(0) = 1u << PIN_MUX;
	GPIO_PMR0C(0) = FUNC_C | (1u << PIN_NPCS0);
	GPIO_PMR1S(0) = FUNC_C;
	GPIO_PMR1C(0) = 1u << PIN_NPCS0;
	GPIO_GPERC(0) = FUNC_C | (1u << PIN_NPCS0);
	state = ST_OFF;
}

void radio_off(void)
{
	tx_on = 0;
	spi_stop();
	sw_req = SW_NONE;
	adf_ce(0);
	ring_reset();
	state = ST_OFF;
}

int radio_rx(const struct rf_plan *p, uint32_t rx_hz)
{
	uint32_t r0;

	if (!radio_r0(rx_hz, 1, &r0))
		return 0;
	tx_on = 0;
	spi_stop();
	sw_req = SW_NONE;
	adf_ce(0);
	delay_ms(1);
	adf_ce(1);                          /* regulator ready, 10 us */
	delay_ms(1);                        /* crystal settling, 1 ms */
	rx_r1 = r1_for(rx_hz - IF_HZ);
	adf_write(rx_r1);                   /* VCO on */
	delay_ms(1);                        /* VCO settling, 0.7 ms */
	adf_write(p->r3);                   /* Tx/Rx clocks */
	adf_write(R5_IF_CAL);               /* coarse IF filter calibration */
	delay_ms(1);                        /* 0.2 ms */
	adf_write(R9_AGC);
	adf_write(p->r13);
	adf_write(R15_SPI);
	adf_write(r0);                      /* PLL on, receive */
	delay_ms(1);                        /* PLL settling, 40 us */
	adf_write(p->r4);                   /* demodulator on */
	/* AFC per mode: never for 4FSK (user's rule; the plans already
	 * have it off, this makes sure). */
	adf_write(p->four ? p->r10 & ~R10_AFC_ENABLE : p->r10);
	rx_r0 = r0;
	cur_bitrate = p->bitrate;
	cur_r3 = p->r3;
	sw_bit_cycles = CPU_HZ / p->bitrate;
	ring_reset();
	spi_start();
	state = ST_RX;
	return 1;
}

int radio_tx_start(uint32_t tx_hz, uint16_t dev_hz, uint8_t mod,
		   uint8_t level, uint8_t pa)
{
	uint32_t r0, tfd;

	if (state != ST_RX || !radio_r0(tx_hz, 0, &r0))
		return 0;
	/* TFD = dev x level/128 / step, rounded. Datasheet R2 with RF/2:
	 * step = 0.5 x PFD / 2^16 = 0.5 x 3.6864 MHz / 65536 = 28.125 Hz
	 * (225/8); it follows the PFD (R1 R counter 4). */
	tfd = ((uint32_t)dev_hz * level * 8u + 225u * 64u) / (225u * 128u);
	/* TFD 0 is a carrier with no deviation: MMDVMCal's carrier mode (DMR
	 * calibration at TX level 0). */
	if (tfd > 511u || pa > 63u)
		return 0;
	/* Measured on the stick: after this latch CLKOUT stays low (no edge
	 * for 3 ms) until R2 is written; the first rising edge then fetches
	 * the MSB of the byte the SPI slave presents, so bytes and 4FSK
	 * dibits stay aligned, and the PA ramp-up (16 bits) overlaps the
	 * start of the preamble. */
	tx_r1 = r1_for(tx_hz);
	if (tx_r1 != rx_r1)                 /* VCO_ADJUST band change */
		adf_write(tx_r1);
	sw_r0(r0, 1);                       /* PLL to TX, timed to CLKOUT */
	delay_ms(1);                        /* PLL settling, 40 us */
	tx_r2 = 2u | ((uint32_t)mod << 4) | R2_PA_ENABLE | R2_RAMP_SLOW |
		R2_BIAS_9UA | ((uint32_t)pa << 13) | (tfd << 19);
	adf_write(tx_r2);
	state = ST_TX;
	return 1;
}

int radio_tx_drained(void)
{
	/* Empty ring and two idle bytes: the last data byte has left the
	 * SPI shift register. */
	return tx_head == tx_tail && tx_idle >= 2u;
}

void radio_tx_stop(void)
{
	uint32_t ramp_ms;

	if (state != ST_TX)
		return;
	/* PA off through PA_ENABLE only: it ramps down (datasheet, Register
	 * 2) while modulation, deviation and the data clock stay as they
	 * were. 63 codes at 4 codes per bit = 16 bits; allow 32. */
	adf_write(tx_r2 & ~R2_PA_ENABLE);
	ramp_ms = cur_bitrate ? (32000u + cur_bitrate - 1u) / cur_bitrate : 10u;
	delay_ms(ramp_ms + 1u);
	if (tx_idle)                        /* the closing idle run is normal */
		st_under--;
	if (tx_r1 != rx_r1)
		adf_write(rx_r1);
	sw_r0(rx_r0, 0);                    /* back to receive, timed */
	cpu_irq_disable();
	rx_head = rx_tail = 0;
	tx_head = tx_tail = 0;
	cpu_irq_enable();
	state = ST_RX;
}

int radio_transmitting(void)
{
	return state == ST_TX;
}

/* ---------------------------------------------------------------- rings */

uint32_t radio_rx_count(void)
{
	uint32_t h = rx_head, t = rx_tail;
	return h >= t ? h - t : h + RX_RING - t;
}

int radio_rx_get(void)
{
	uint32_t t = rx_tail;
	int b;
	if (t == rx_head)
		return -1;
	b = rx_buf[t];
	rx_tail = (t + 1u == RX_RING) ? 0u : t + 1u;
	return b;
}

uint32_t radio_tx_space(void)
{
	uint32_t h = tx_head, t = tx_tail;
	uint32_t used = h >= t ? h - t : h + TX_RING - t;
	return TX_RING - 1u - used;
}

uint32_t radio_tx_count(void)
{
	uint32_t h = tx_head, t = tx_tail;
	return h >= t ? h - t : h + TX_RING - t;
}

void radio_tx_put(uint8_t b)
{
	uint32_t h = tx_head, n = (h + 1u == TX_RING) ? 0u : h + 1u;
	if (n == tx_tail)
		return;                     /* caller checks the space */
	tx_buf[h] = b;
	tx_head = n;
}

#ifdef DV4MINI_DEBUG
/* Diagnostic: CLKOUT edges now, from the main loop (interrupts on). */
static void clk_sample(uint32_t *e, uint32_t n)
{
	uint32_t t0 = cpu_count(), lvl = GPIO_PVR(0) & PIN_SCK_MASK, k = 0, t;
	uint32_t lim = sw_bit_cycles ? sw_bit_cycles * 4u : CYCLES_PER_MS;

	while (k < n && (t = cpu_count() - t0) < lim) {
		uint32_t now = GPIO_PVR(0) & PIN_SCK_MASK;
		if (now != lvl) {
			e[k++] = (t & ~1u) | (now ? 1u : 0u);
			lvl = now;
		}
	}
	while (k < n)
		e[k++] = 0;
}
#endif

/* AFC and RSSI readbacks (receive only; main loop context). */
int radio_readbacks(uint16_t *afc, uint16_t *rssi)
{
	if (state != ST_RX || sw_req != SW_NONE)
		return 0;
	*afc = adf_readback(ADF_RB_AFC);
	*rssi = adf_readback(ADF_RB_RSSI);
	return 1;
}

/* One RSSI readback (receive only; main loop context). */
int radio_rssi(uint16_t *rssi)
{
	if (state != ST_RX || sw_req != SW_NONE)
		return 0;
	*rssi = adf_readback(ADF_RB_RSSI);
	return 1;
}

/* DEMOD_CLK of the receive plan, Hz (R3 DB9:6 divides the crystal). */
uint32_t radio_demod_hz(void)
{
	uint32_t div = (cur_r3 >> 6) & 0xFu;
	return div ? XTAL_HZ / div : 0u;
}

void radio_counts(uint32_t *rx_bytes, uint32_t *overruns)
{
	*rx_bytes = st_rx;
	*overruns = st_ovr;
}

#ifdef DV4MINI_DEBUG
void radio_diag(struct radio_diag *d)
{
	clk_sample(d->clk, 12);
	d->rx_bytes = st_rx;
	d->rx_drops = st_drop;
	d->tx_bytes = st_tx;
	d->tx_underruns = st_under;
	d->overruns = st_ovr;
	d->late = st_late;
	d->shift_cyc = sw_shift_cyc;
	for (int i = 0; i < 2; i++) {
		d->entry[i] = sw_entry_lvl[i];
		d->wait[i] = sw_wait[i];
		for (int j = 0; j < 6; j++)
			d->edge[i][j] = sw_edge[i][j];
	}
	d->bit_cyc = sw_bit_cycles;
	d->lock = (uint8_t)((GPIO_PVR(0) >> PIN_MUX) & 1u);
	d->state = state;
	d->rssi_raw = state == ST_RX ? adf_readback(ADF_RB_RSSI) : 0;
}
#endif
