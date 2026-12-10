// DEVICE BENCH (the device-bench branch, not for upstream): tests run on the instrument from a serial
// monitor, for the session-memory plan's flash gate. One letter a command:
//   h  this list
//   i  the flash chip's JEDEC ID (maker, type, capacity)
//   g  the gap 0x601E1000-0x601E8000, read only: how many bytes of each sector aren't 0xFF
//   b  the bit test, in the scratch sector only (it erases that sector first), the DAC muted
//   v  check the scratch sector, as after a power cycle: what b left, and nothing else moved
//   l  the listen test on or off: one single-bit program every 2 s while you play
//   d  the first double tap on the looper with value 8 (keep that), till the next bank load; nothing saved
//   k  keep that (looper action 8), c clear the looper (action 4), s the looper's state and Keep that's ring
// Nothing here writes anywhere but the scratch sector, a sector of the gap nobody claims (the user kit's
// header is 0x601E0000, the presets 0x601E8000, the plan's map and sessions 0x601E1000-0x601E4000).

static const uint32_t bench_scratch = 0x601E5000;
static_assert(bench_scratch >= 0x601E4000 && bench_scratch + flash_sector <= 0x601E8000, "the scratch sector stays in the unclaimed gap");
static const uint32_t bench_listen_from = 8;   // pages 8-15 of the scratch sector are the listen test's

static uint32_t bench_us(uint32_t cycles) { return cycles / (F_CPU_ACTUAL / 1000000); }

// The JEDEC ID (9F), as the core's flash routines talk to the chip: interrupts off, from RAM. noinline
// so it can't be folded into a FLASHMEM caller and run from the flash it is talking to.
__attribute__((noinline)) static uint32_t bench_jedec_id() {
  __disable_irq();
  FLEXSPI_LUTKEY = FLEXSPI_LUTKEY_VALUE;
  FLEXSPI_LUTCR = FLEXSPI_LUTCR_UNLOCK;
  FLEXSPI_LUT60 = FLEXSPI_LUT_INSTRUCTION(FLEXSPI_LUT_OPCODE_CMD_SDR, FLEXSPI_LUT_NUM_PADS_1, 0x9F)
                | (FLEXSPI_LUT_INSTRUCTION(FLEXSPI_LUT_OPCODE_READ_SDR, FLEXSPI_LUT_NUM_PADS_1, 3) << 16);
  FLEXSPI_LUT61 = 0;
  FLEXSPI_LUT62 = 0;
  FLEXSPI_LUT63 = 0;
  FLEXSPI_IPRXFCR = FLEXSPI_IPRXFCR_CLRIPRXF;
  FLEXSPI_IPCR0 = 0;
  FLEXSPI_IPCR1 = FLEXSPI_IPCR1_ISEQID(15) | FLEXSPI_IPCR1_IDATSZ(3);
  FLEXSPI_IPCMD = FLEXSPI_IPCMD_TRG;
  while (!(FLEXSPI_INTR & FLEXSPI_INTR_IPCMDDONE)) ;
  FLEXSPI_INTR = FLEXSPI_INTR_IPCMDDONE;
  asm("" ::: "memory");
  uint32_t id = FLEXSPI_RFDR0;
  FLEXSPI_MCR0 |= FLEXSPI_MCR0_SWRESET;   // as the core's flash_wait leaves it
  while (FLEXSPI_MCR0 & FLEXSPI_MCR0_SWRESET) ;
  __enable_irq();
  return id & 0xFFFFFF;
}

FLASHMEM static void bench_help() {
  Serial.println("device-bench: h help, i flash ID, g gap survey, b bit test (erases the scratch sector), v verify, l listen test on/off, d double tap keeps, k keep that, w keep's silence 2/3/4 s, a after a keep, p pickup on/off, e list the loop, c clear the looper, s looper state");
}

FLASHMEM static void bench_id() {
  uint32_t id = bench_jedec_id();
  Serial.printf("flash ID: %02lX %02lX %02lX", id & 0xFF, (id >> 8) & 0xFF, (id >> 16) & 0xFF);
  if (id == 0x1540EF) Serial.println(" (Winbond W25Q16JV-IQ/JQ)");
  else if (id == 0x1570EF) Serial.println(" (Winbond W25Q16JV-IM/JM)");
  else Serial.println(" (not a W25Q16JV: look it up)");
}

FLASHMEM static void bench_dump(const char *label, uint32_t at, uint32_t n) {
  const uint8_t *p = (const uint8_t *)at;
  Serial.printf("%s %08lX:", label, at);
  for (uint32_t k = 0; k < n; k++) Serial.printf(" %02X", p[k]);
  Serial.println();
}

FLASHMEM static void bench_gap() {
  bench_dump("kit header", 0x601E0000, 16);
  for (uint32_t s = 0x601E1000; s < 0x601E8000; s += flash_sector) {
    const uint8_t *p = (const uint8_t *)s;
    uint32_t n = 0, first = flash_sector;
    for (uint32_t k = 0; k < flash_sector; k++) if (p[k] != 0xFF) { n++; if (first == flash_sector) first = k; }
    Serial.printf("  %08lX: %4lu of 4096 bytes not FF%s", s, n, s == bench_scratch ? " (scratch)" : "");
    if (n) { Serial.printf(", from +%lu:", first); for (uint32_t k = first; k < first + 16 && k < flash_sector; k++) Serial.printf(" %02X", p[k]); }
    Serial.println();
  }
  bench_dump("presets", 0x601E8000, 16);
}

// What the bit test leaves: pages 0 and 1 all 0x00, page 2 all 0x55, pages 3 to 7 all 0xFF. Pages 8-15
// are the listen test's, cleared a bit at a time from their start, so only reported.
FLASHMEM static uint32_t bench_check(bool quiet) {
  const uint8_t *base = (const uint8_t *)bench_scratch;
  uint32_t wrong = 0;
  for (uint32_t k = 0; k < bench_listen_from * 256; k++) {
    uint8_t want = k < 512 ? 0x00 : k < 768 ? 0x55 : 0xFF;
    if (base[k] != want) {
      if (!quiet && wrong < 10) Serial.printf("  +%lu (page %lu): %02X, not %02X\n", k, k / 256, base[k], want);
      wrong++;
    }
  }
  uint32_t cleared = 0;
  for (uint32_t k = bench_listen_from * 256; k < flash_sector; k++) cleared += 8 - __builtin_popcount(base[k]);
  Serial.printf("verify: %lu bytes of pages 0-7 not as the bit test leaves them; listen test: %lu bits cleared\n", wrong, cleared);
  return wrong;
}

// Every bit of page 0 cleared one program at a time, a byte written each time, so each byte is programmed
// eight times, each over the bits already cleared; then page 1 the same with the whole page written each
// time (0xFF but the one new bit). Page 2, programmed once beforehand with 0x55, is the neighbour that
// must not move; pages 3-7 must stay erased. Each program is read back over its whole page.
FLASHMEM static void bench_bits() {
  uint8_t *base = (uint8_t *)bench_scratch;
  uint32_t before = 0;
  for (uint32_t k = 0; k < flash_sector; k++) if (base[k] != 0xFF) before++;
  Serial.printf("bit test: the scratch sector had %lu bytes not FF; erasing it, the DAC muted\n", before);
  Serial.flush();
  digitalWrite(_MUTE_PIN, LOW);
  uint32_t c0 = ARM_DWT_CYCCNT;
  flash_erase(base, flash_sector);
  uint32_t erase_us = bench_us(ARM_DWT_CYCCNT - c0);
  uint32_t left = 0;
  for (uint32_t k = 0; k < flash_sector; k++) if (base[k] != 0xFF) left++;
  static uint8_t buf[256];
  memset(buf, 0x55, sizeof buf);
  flash_program(base + 512, buf, 256);
  uint32_t wrong = 0, programs = 0;
  uint32_t tmin[2] = {~0UL, ~0UL}, tmax[2] = {0, 0};
  uint64_t tsum[2] = {0, 0};
  for (uint32_t page = 0; page < 2; page++) {
    uint8_t *pg = base + page * 256;
    for (uint32_t bit = 0; bit < 2048; bit++) {
      uint32_t byte = bit >> 3;
      uint8_t v = (uint8_t)~(1u << (bit & 7));
      if (page == 1) { memset(buf, 0xFF, sizeof buf); buf[byte] = v; }
      uint32_t c = ARM_DWT_CYCCNT;
      if (page == 0) flash_program(pg + byte, &v, 1);
      else flash_program(pg, buf, 256);
      c = ARM_DWT_CYCCNT - c;
      programs++;
      if (c < tmin[page]) tmin[page] = c;
      if (c > tmax[page]) tmax[page] = c;
      tsum[page] += c;
      for (uint32_t k = 0; k < 256; k++) {
        uint8_t want = k < byte ? 0x00 : k > byte ? 0xFF : (uint8_t)(0xFF << ((bit & 7) + 1));
        if (pg[k] != want) {
          if (wrong < 10) Serial.printf("  page %lu, bit %lu: +%lu reads %02X, not %02X\n", page, bit, k, pg[k], want);
          wrong++;
        }
      }
    }
  }
  digitalWrite(_MUTE_PIN, HIGH);
  Serial.printf("bit test: erase %lu us (%lu bytes not FF after it); %lu programs, %lu wrong reads\n", erase_us, left, programs, wrong);
  for (uint32_t page = 0; page < 2; page++) {
    Serial.printf("  page %lu (%s): a program took %lu-%lu us, %lu on average, interrupts off throughout\n", page,
                  page ? "256 bytes each" : "1 byte each", bench_us(tmin[page]), bench_us(tmax[page]), bench_us((uint32_t)(tsum[page] / 2048)));
  }
  bench_check(false);
  Serial.println("bit test done: switch off, switch on, open the monitor again and send v");
}

static bool bench_listening = false;
static uint32_t bench_listen_ms = 0;

// One more bit of pages 8-15 cleared, the first not yet cleared, so it carries on across power cycles
FLASHMEM static void bench_listen_step() {
  uint8_t *base = (uint8_t *)bench_scratch;
  for (uint32_t k = bench_listen_from * 256; k < flash_sector; k++) {
    if (base[k] == 0x00) continue;
    uint8_t old = base[k];
    uint8_t bit = __builtin_ctz(old);
    uint8_t v = (uint8_t)~(1u << bit);
    uint32_t c = ARM_DWT_CYCCNT;
    flash_program(base + k, &v, 1);
    c = ARM_DWT_CYCCNT - c;
    bool ok = base[k] == (uint8_t)(old & v);
    Serial.printf("listen: +%lu bit %u, %lu us interrupts off%s\n", k, bit, bench_us(c), ok ? "" : ", READ BACK WRONG");
    return;
  }
  Serial.println("listen: pages 8-15 are all cleared; b erases the sector again");
  bench_listening = false;
}

// Called at the top of loop(): the build's banner when a monitor opens the port, then its commands
static void bench_poll() {
  static bool announced = false;
  if (Serial.dtr() != announced) {
    announced = Serial.dtr();
    if (announced) {
      Serial.printf("device-bench: firmware %d, built %s %s, up %lu ms\n", version_ID, __DATE__, __TIME__, millis());
      bench_help();
    }
  }
  while (Serial.available()) {
    switch (Serial.read()) {
      case 'h': bench_help(); break;
      case 'i': bench_id(); break;
      case 'g': bench_gap(); break;
      case 'b': bench_bits(); break;
      case 'v': bench_check(false); break;
      case 'd':
        current_sysex_parameters[double_tap_control_adress[0]] = looper_adress;
        current_sysex_parameters[double_tap_value_adress[0]] = 8;
        Serial.println("double tap: the looper, value 8 (keep that on an empty looper, else its usual step), till the next bank load");
        break;
      case 'k': looper_action(8); break;
      case 'w':
        keep_silence_ms = keep_silence_ms >= 4000 ? 2000 : keep_silence_ms + 1000;
        Serial.printf("keep that: the hands' silence before what's kept is %lu ms\n", (unsigned long)keep_silence_ms);
        break;
      case 'e': {
        static const char *kinds[] = {"start", "let go", "retune", "drum"};
        uint16_t n = loop_event_count;
        Serial.printf("loop: %u events, %lu ms (voice 0-11 harp string, 12-15 chord voice)\n", (unsigned)n, (unsigned long)loop_length_ms);
        for (uint16_t i = 0; i < n && i < 600; i++) {
          const loop_event &e = loop_events[i];
          Serial.printf("  %6lu %-6s v%-2u note %3u vel %3u\n", (unsigned long)e.t, e.kind < 4 ? kinds[e.kind] : "?", (unsigned)e.voice, (unsigned)e.midi_note, (unsigned)e.midi_velocity);
        }
        break;
      }
      case 'p':
        keep_pickup = !keep_pickup;
        Serial.printf("keep that: a first note up to a beat ahead of a bar line %s\n", keep_pickup ? "is a pickup" : "starts the loop a bar early");
        break;
      case 'a':
        keep_after = (keep_after + 1) % 3;
        Serial.printf("keep that, after a keep the double tap: %s\n", keep_after == 0 ? "clears the loop" : keep_after == 1 ? "stops the loop, then clears it" : "takes the looper's usual steps");
        break;
      case 'c': looper_action(4); Serial.println("looper cleared"); break;
      case 's':
        Serial.printf("looper state %u (0 empty, 1 recording, 2 playing, 3 stopped, 4 counting in), %u events, %lu ms; ring %u events, open voices %04X%s%s; silence %lu ms, after a keep %u, pickup %u\n",
                      (unsigned)looper_state, (unsigned)loop_event_count, (unsigned long)loop_length_ms, (unsigned)keep_ring_count, (unsigned)keep_ring_open,
                      keep_ring_frozen ? ", frozen" : "", keep_pending ? ", waiting for a bar line" : "", (unsigned long)keep_silence_ms, (unsigned)keep_after, (unsigned)keep_pickup);
        break;
      case 'l':
        bench_listening = !bench_listening;
        bench_listen_ms = millis();
        Serial.println(bench_listening ? "listen test on: a single-bit program every 2 s; play, and listen (headphones, then USB audio)" : "listen test off");
        break;
    }
  }
  if (bench_listening && millis() - bench_listen_ms >= 2000) {
    bench_listen_ms = millis();
    bench_listen_step();
  }
}
