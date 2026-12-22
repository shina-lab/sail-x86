#pragma once

#include "../emu-shared/integers.h"
#include "../emu-shared/x86-mxcsr.h"
#include "devices.h"
#include "apic.h"
#include "pm.h"
#include "framebuffer.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// Physical memory manager for system-level emulation.
// Flat array backing guest physical address space.
class PhysicalMemory {
public:
  static constexpr u64 DEFAULT_RAM_SIZE = 512ULL * 1024 * 1024; // 512 MB

  PhysicalMemory() = default;
  ~PhysicalMemory();

  PhysicalMemory(const PhysicalMemory &) = delete;
  PhysicalMemory &operator=(const PhysicalMemory &) = delete;

  bool init(u64 size = DEFAULT_RAM_SIZE);

  // Load a BIOS ROM image. Mapped at both the high alias
  // (0x100000000 - rom_size .. 0xFFFFFFFF) and the legacy area
  // (0x100000 - rom_size .. 0xFFFFF).
  void load_rom(const u8 *data, size_t len);

  u8 read8(u64 paddr) const;
  u16 read16(u64 paddr) const;
  u32 read32(u64 paddr) const;
  u64 read64(u64 paddr) const;

  void write8(u64 paddr, u8 val);
  void write16(u64 paddr, u16 val);
  void write32(u64 paddr, u32 val);
  void write64(u64 paddr, u64 val);

  // Bulk read/write for arbitrary sizes.
  void read_bytes(u64 paddr, void *buf, u64 len) const;
  void write_bytes(u64 paddr, const void *buf, u64 len);

  u8 *ram_ptr() { return ram; }
  const u8 *ram_ptr() const { return ram; }
  u64 ram_size() const { return size; }

  bool in_ram(u64 paddr) const { return paddr < size; }

  LocalAPIC *lapic = nullptr;
  IOAPIC *ioapic = nullptr;
  BochsVBE *vbe = nullptr;
  VGAText *vga = nullptr;
  bool smram_open = false, smram_active = false;

  // ROM intercept: check if paddr falls in a ROM region, return byte if so.
  bool rom_read(u64 paddr, u8 &out) const;
  bool in_rom(u64 paddr) const;

  // Load a VGA BIOS ROM. Stored separately so SeaBIOS can read it even
  // after clearing C0000. C0000 is writable shadow RAM; the PCI ROM BAR
  // serves the immutable image independently.
  void load_vga_rom(const u8 *data, size_t len, u64 bar_addr);
  void set_vga_rom_bar(u64 addr) { vga_rom_bar = addr; }

private:
  bool video_read(u64 addr, void *buf, u64 len) const;
  bool video_write(u64 addr, const void *buf, u64 len);
  bool apic_read(u64 addr, void *buf, u64 len) const;
  bool apic_write(u64 addr, const void *buf, u64 len);
  u8 *ram = nullptr;
  u64 size = 0;
  u8 *rom_data = nullptr;
  u64 rom_size = 0;
  u8 *vga_rom_data = nullptr;
  u64 vga_rom_size = 0;
  u64 vga_rom_bar = 0;
};

class X86PlatformBase {
public:
  X86PlatformBase() {
    phys_mem.lapic = &lapic;
    phys_mem.ioapic = &ioapic;
    phys_mem.vbe = &vbe;
    phys_mem.vga = &vga;
    lapic.clock = &tsc;
    cmos.clock = &tsc;
    ide0.set_clock(&tsc);
    ide1.set_clock(&tsc);
    ioapic.lapic = &lapic;
    lapic.broadcast_eoi = [this](u8 vector) { ioapic.eoi(vector); };
  }
  MXCSRState mxcsr_state;

  bool should_exit = false;
  int exit_code = 0;

  // Not used in system mode, but kept for API compatibility with user mode.
  u64 brk_base = 0;
  u64 brk_current = 0;
  u64 brk_limit = 0;

  PhysicalMemory phys_mem;

  // Devices
  UART uart;
  PIC pic_master{0x20, true};
  PIC pic_slave{0xA0, false};
  PIT pit;
  KeyboardController kbd;
  CMOS cmos;
  VGAText vga;
  IDEChannel ide0{0x1F0, 0x3F6};  // primary channel, IRQ 14
  IDEChannel ide1{0x170, 0x376};  // secondary channel, IRQ 15
  DMAController dma;
  FloppyController floppy;
  FwCfg fw_cfg;
  PCIConfigSpace pci;
  LocalAPIC lapic;
  IOAPIC ioapic;
  ACPIPM pm;
  BochsVBE vbe;

  void sync_vga_bars() {
    phys_mem.set_vga_rom_bar(pci.vga_rom_bar_addr);
    vbe.lfb_base = pci.vga_lfb_addr;
    vbe.memory_enabled = pci.vga_memory_enabled();
    phys_mem.smram_open = pci.smram_open();
  }
  u8 imcr_index = 0;
  bool imcr_apic = false;
  bool irq_lines[16] = {};

  void set_irq(unsigned irq, bool asserted) {
    if (irq >= 16) return;
    if (asserted && !irq_lines[irq]) {
      if (irq < 8) pic_master.raise_irq(irq);
      else pic_slave.raise_irq(irq - 8);
    }
    irq_lines[irq] = asserted;
    // The PC/AT timer is wired to IOAPIC INTIN2 (MP/ACPI ISA IRQ0 override).
    ioapic.set_irq(irq == 0 ? 2 : irq, asserted);
  }
  void pulse_irq(unsigned irq) {
    set_irq(irq, false);
    set_irq(irq, true);
    set_irq(irq, false);
  }
  u8 read_keyboard(u16 port) {
    u8 value = kbd.read(port);
    // Each byte in the controller output buffer has its own IRQ edge.
    // Lower the line when the host consumes a byte, even if more are queued.
    if (port == 0x60) set_irq(1, false);
    return value;
  }
  bool pic_connected() const {
    return lapic.enabled() ? (lapic.accepts_pic() || ioapic.accepts_pic()) : !imcr_apic;
  }
  bool interrupt_pending() {
    set_irq(8, cmos.has_irq());
    latch_ide_irqs();
    if (pic_slave.has_pending()) pic_master.raise_irq(2);
    return lapic.pending() >= 0 || (pic_connected() && pic_master.has_pending());
  }

  // Simulated TSC: incremented each instruction step.
  // Used instead of host RDTSC so timer calibration matches PIT timing.
  u64 tsc = 0;
  u64 tsc_bias = 0;  // WRMSR changes the timestamp, leaving the timer source intact.

  // Pending external interrupt (checked by Sail model)
  bool pending_irq = false;
  u8 pending_irq_vector = 0;

  // Pending SMI (set by port 0xB2 write, cleared by Sail model)
  bool smi_pending = false;
  u8 apmc_status = 0;  // APM Status register (port 0xB3)

  // Reboot pending (set by port 0xCF9 write or keyboard 0xFE)
  bool reboot_pending = false;

  // Echo the firmware debug console (port 0x402) to stderr
  bool bios_debug = false;

  // Hand a freshly asserted IDE interrupt to the PIC at once, at the port
  // access that raised it, the way the 8259 latches an edge.  Waiting for
  // the next instruction boundary with IF=1 loses it when the driver reads
  // the status register (deasserting INTRQ) inside its interrupt handler,
  // as libata does after every PIO block.
  void latch_ide_irqs() {
    auto latch = [this](IDEChannel &ide, unsigned irq) {
      ide.tick();
      if (ide.irq_pending) {
        ide.irq_pending = false;
        set_irq(irq, false);
        set_irq(irq, true);
      }
      set_irq(irq, ide.irq_asserted);
    };
    latch(ide0, 14);
    latch(ide1, 15);
  }

  // Software TLB: 1024-entry direct-mapped, indexed by VPN[9:0].
  // Each entry caches a 4KB page translation, valid for the access keys
  // (tlb_key in paging.sail) whose permission check it passed.
  static constexpr int TLB_SIZE = 1024;
  struct TLBEntry {
    u64 vpn;       // Virtual page number (addr >> 12)
    u64 ppn;       // Physical page number (paddr >> 12)
    u16 keys;      // Bit k set: checked for access key k; 0 = invalid
  };
  TLBEntry tlb[TLB_SIZE] = {};
};
