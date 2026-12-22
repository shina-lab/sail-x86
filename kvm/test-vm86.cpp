// Run the same monitor and virtual-8086 or protected-mode program on the
// Sail system model and KVM. Both enter through IRETD, then halt in the
// monitor. Compare registers, saved frames and application memory.
// --model-only also runs without /dev/kvm, checking the expected exit vector.
// --slice=K/N runs every Nth test from the Kth on.
// --check-reuse also compares the raw hardware state with a fresh VM.

#include "sail_x86_model.h"
#include "x86-helpers.h"
#include "shuffle-forms.h"
#include "packed-arithmetic.h"
#include "ne-convert.h"
#include "vex-sha-sm.h"
#include "fma3-forms.h"
#include "packed-dot.h"
#include "packed-conversions.h"
#include "vector-moves.h"
#include "vpmov.h"
#include "packed-select.h"
#include "half-fma.h"
#include "two-table.h"
#include "packed-half.h"
#include "packed-multiply.h"
#include "packed-shifts.h"
#include "permute-forms.h"
#include "evex-bitops.h"
#include "packed-bit-ops.h"
#include "tsx-profile.h"
#include "scalar-conversions.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <cpuid.h>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <linux/kvm.h>
#include <optional>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

static constexpr u32 MEM_SIZE = 0x100000;
static constexpr u32 PD = 0x1000, PT = 0x2000, GDT = 0x3000, IDT = 0x4000;
static constexpr u32 TSS = 0x5000, ENTRY = 0x8000, HANDLERS = 0x8100;
static constexpr u32 ENTRY_SP = 0x9800, KERNEL_SP = 0xa000;
static constexpr u32 VM_CODE = 0x20000, VM_STACK = 0x30000;
static constexpr u32 VM_FLAG = 1 << 17, VIF_FLAG = 1 << 19, VIP_FLAG = 1 << 20;
static constexpr u32 IO_MAP = 0xa0, TSS_LIMIT = IO_MAP + 8192;
static constexpr u32 ARITH = 0x8d5;
using Bytes = std::vector<u8>;

struct Nmi {
  bool blocked, pending;
  bool operator==(const Nmi &) const = default;
};

struct Test {
  std::string name;
  Bytes code;
  u32 flags = 0x23002; // VM=1, IOPL=3; no single step or external interrupts
  u32 cr4 = 0;
  u32 ip = 0x100;
  u32 sp = 0x1234ff00; // stack addressing uses SP, preserving upper ESP
  u16 cs = VM_CODE >> 4;
  unsigned vector = 3; // INT3 ends successful programs, even at IOPL < 3
  u32 error = 0;
  bool supervisor_data = false;
  bool allow_io = false;
  bool alignment_mask = false;
  bool supervisor_ivt = false;
  u8 gate_type = 0xe;
  u8 gate_dpl = 3;
  u32 kernel_stack_base = 0;
  u32 kernel_stack_limit = 0xfffff;
  u8 kernel_stack_access = 0x93;
  u8 kernel_stack_flags = 0xc;
  u32 kernel_sp = KERNEL_SP;
  std::vector<std::pair<u32, Bytes>> patches;
  bool check_descriptor_accessed = false;
  // IA32_SYSENTER_CS, _ESP and _EIP (174H-176H), zero unless given.
  u32 sysenter_cs = 0, sysenter_esp = 0, sysenter_eip = 0;
  u64 star = 0; // a nonzero STAR also enables EFER.SCE in these tests
  // True if a virtual-8086 interrupt frame is expected on return.
  bool vm86_frame = true;
  // Stack descriptor for an IRETD into protected mode (initial VM=0).
  bool user_stack32 = false;

  // SIMD cases enable enough state to check upper bits even on #UD.
  u32 xcr0 = 0;
  u8 simd_reads = 0; // bit i selects a vector input
  u8 xmm0_bytes = 16;
  int blend_mask = -1;
  bool x87 = false;
  bool has_avx512pf = true;
  bool has_avx512_fp16 = true;
  bool has_avx512_vp2intersect = true;
  bool has_avx_vnni = true;
  bool has_enqcmd = true;
  bool has_ptwrite = false;
  bool has_serialize = true;
  bool has_waitpkg = true;
  u32 undefined_eax = 0; // only on normal completion
  u32 env_addr = 0;
  std::array<u8, 28> env_undefined{}; // bits of a saved x87 environment

  bool ring1_gate = false;
  bool invalid_ss1 = false;
  std::optional<Nmi> nmi;
  // KVM emulates what the case observes differently from the processor:
  // compare it with the model only.
  bool model_only = false;
  u16 gdt_limit() const { return ring1_gate ? 71 : (flags & VM_FLAG) ? 31 : 55; }
};

static constexpr u32 MSR_STAR = 0xc0000081;
static constexpr u32 MSR_SYSENTER_CS = 0x174, MSR_SYSENTER_ESP = 0x175, MSR_SYSENTER_EIP = 0x176;

template <typename T> static void store(Bytes &mem, u32 addr, T value) {
  assert(addr + sizeof(value) <= mem.size());
  memcpy(mem.data() + addr, &value, sizeof(value));
}

static u64 descriptor(u32 base, u32 limit, u8 access, u8 flags) {
  return (limit & 0xffffULL) | ((base & 0xffffULL) << 16) |
         (((base >> 16) & 0xffULL) << 32) | (u64(access) << 40) |
         (((limit >> 16) & 0xfULL) << 48) | (u64(flags) << 52) |
         (u64(base >> 24) << 56);
}

static Bytes image(const Test &t, u32 fill) {
  Bytes mem(MEM_SIZE);
  store<u32>(mem, PD, PT | 7);
  for (unsigned i = 0; i < MEM_SIZE / 4096; i++)
    store<u32>(mem, PT + i * 4, i * 4096 | 7);
  // Tables, monitor and its stack are inaccessible to virtual-8086 code.
  for (unsigned i = 1; i < 16; i++)
    store<u32>(mem, PT + i * 4, i * 4096 | 3);
  if (t.supervisor_data) store<u32>(mem, PT + 0x50 * 4, 0x50000 | 3);
  if (t.supervisor_ivt) store<u32>(mem, PT, 3);
  store<u64>(mem, GDT + 8, descriptor(0, 0xfffff, 0x9b, 0xc));
  store<u64>(mem, GDT + 16, descriptor(t.kernel_stack_base, t.kernel_stack_limit,
                                      t.kernel_stack_access, t.kernel_stack_flags));
  store<u64>(mem, GDT + 24, descriptor(TSS, TSS_LIMIT, 0x8b, 0));
  if (!(t.flags & VM_FLAG)) {
    store<u64>(mem, GDT + 32, descriptor(VM_CODE, 0xffff, 0xfb, 0));
    store<u64>(mem, GDT + 40, descriptor(VM_STACK, 0xffff, 0xf3, t.user_stack32 ? 4 : 0));
    // A DPL 3 call gate to the same HLT as INT3.
    u64 attr = (t.gate_type & 8) ? 0xec : 0xe4;
    store<u64>(mem, GDT + 48, (HANDLERS + 3 * 16) | (8ULL << 16) | (attr << 40));
  }
  store<u32>(mem, TSS + 4, t.kernel_sp);
  store<u16>(mem, TSS + 8, 0x10);
  store<u16>(mem, TSS + 102, IO_MAP);
  std::fill(mem.begin() + TSS + IO_MAP - 32, mem.begin() + TSS + TSS_LIMIT + 1, 0xff);
  if (t.allow_io) mem[TSS + IO_MAP + 0xe0 / 8] = 0;
  for (unsigned vec = 0; vec < 256; vec++) {
    u32 addr = HANDLERS + vec * 16;
    store<u64>(mem, IDT + vec * 8,
               (addr & 0xffffULL) | (8ULL << 16) |
               (u64(0x80 | t.gate_type | (t.gate_dpl << 5)) << 40) |
               (u64(addr >> 16) << 48));
    mem[addr] = 0xf4;
  }
  // Touch the monitor tables before entering VM86. An EPT fault during
  // INT delivery can make KVM reinject the interrupt, whose VM-entry
  // semantics differ from executing INT with insufficient IOPL.
  Bytes entry = {0x50}; // preserve EAX
  for (u32 addr : {0U, GDT, IDT, TSS, TSS + 4096, TSS + 8192}) {
    entry.push_back(0xa1); // mov eax, [addr]
    for (unsigned i = 0; i < 4; i++) entry.push_back(addr >> (i * 8));
  }
  entry.insert(entry.end(), {0x58, 0xcf}); // pop eax; IRETD
  std::copy(entry.begin(), entry.end(), mem.begin() + ENTRY);
  bool vm86 = (t.flags & VM_FLAG) != 0;
  const u32 frame[] = {t.ip, vm86 ? t.cs : 0x23U, t.flags | (fill & ARITH), t.sp,
                       vm86 ? VM_STACK >> 4 : 0x2bU, 0x4000, 0x5000, 0x6000, 0x7000};
  memcpy(mem.data() + ENTRY_SP, frame, sizeof(frame));
  assert(u32(t.cs) * 16 + t.ip + t.code.size() + 1 <= MEM_SIZE);
  std::copy(t.code.begin(), t.code.end(), mem.begin() + u32(t.cs) * 16 + t.ip);
  mem[u32(t.cs) * 16 + t.ip + t.code.size()] = 0xcc;
  // Data read by the memory and string tests, identical for both fills.
  store<u32>(mem, 0x50100, 0x89abcdef);
  for (const auto &[addr, bytes] : t.patches)
    std::copy(bytes.begin(), bytes.end(), mem.begin() + addr);
  // Distinct sentinels let us check the write even for unspecified bytes.
  if (t.env_addr)
    for (unsigned i = 0; i < t.env_undefined.size(); ++i)
      if (t.env_undefined[i]) mem[t.env_addr + i] = fill ? 0xa5 : 0x5a;
  return mem;
}

struct Simd {
  std::array<std::array<u8, 64>, 8> zmm{};
  std::array<u64, 8> k{};
  u32 mxcsr = 0x1f80;
};

// Normal values in both single and double precision.
static std::array<u8, 64> simd_operand(int reg) {
  std::array<u8, 64> bytes;
  for (int i = 0; i < 64; i += 4) {
    u32 v = (reg == 2 ? 0x402bcdef : 0x3fc01234) + 0x100 * i;
    memcpy(&bytes[i], &v, 4);
  }
  return bytes;
}

static Simd simd_inputs(const Test &t, u32 fill) {
  Simd s;
  s.k.fill(u64(fill) << 32 | fill);
  for (int i = 0; i < 8; i++) {
    s.zmm[i].fill(fill);
    if (t.simd_reads & (1 << i))
      memcpy(s.zmm[i].data(), simd_operand(i).data(), i == 0 ? t.xmm0_bytes : 64);
  }
  if (t.blend_mask >= 0) {
    // Supply both mask values for dword and qword selections.
    auto &mask = s.zmm[t.blend_mask];
    for (int i = 0; i < (t.blend_mask == 0 ? 16 : 32); i += 4) {
      u32 bits = (0x96 >> (i / 4)) & 1 ? 0x80000000 : 0x7fffffff;
      memcpy(mask.data() + i, &bits, 4);
    }
  }
  return s;
}

struct Result {
  std::array<u32, 8> gpr;
  u32 ip, flags, cr2;
  std::array<u16, 6> seg;
  Bytes mem;
  Simd simd;
  kvm_fpu fpu{};
  Nmi nmi{};
};

static u32 monitor_stack_addr(const Test &t, const Result &r) {
  u32 sp = (t.kernel_stack_flags & 4) ? r.gpr[4] : r.gpr[4] & 0xffff;
  u32 addr = t.kernel_stack_base + sp;
  // Interrupt entry replaces ESP/SP with the TSS monitor stack. Diagnose
  // an incorrect width in generated models before indexing the saved frame.
  if (addr + 40 > MEM_SIZE)
    fprintf(stderr, "%s: monitor stack outside RAM: ESP=%08x base=%08x\n",
            t.name.c_str(), r.gpr[4], t.kernel_stack_base);
  assert(addr + 40 <= MEM_SIZE);
  return addr;
}

static Result run_model(const Test &t, const Bytes &mem, u32 fill, bool kvm_guest) {
  x86::Model m;
  m.model_init();
  m.zinitializze_registers(UNIT);
  x86::enable_all_features(m);
  m.zhas_avx512pf = t.has_avx512pf;
  m.zhas_avx512_fp16 = t.has_avx512_fp16;
  m.zhas_avx512_vp2intersect = t.has_avx512_vp2intersect;
  m.zhas_avx_vnni = t.has_avx_vnni;
  m.zhas_enqcmd = t.has_enqcmd;
  m.zhas_ptwrite = t.has_ptwrite;
  if (kvm_guest) {
    m.zrtm_force_abort = host_tsx_profile().force_abort;
    m.zhas_tsxldtrk = host_tsx_profile().load_tracking;
  }
  m.zhas_serializze = t.has_serialize;
  m.zhas_waitpkg = t.has_waitpkg;
  m.zx87_init(UNIT);
  // A fault on a near CALL target leaves a stack write only on Intel.
  m.zvendor = __builtin_cpu_is("amd") ? x86::zVendor_AMD : x86::zVendor_Intel;
  m.zkvm_guest = kvm_guest;
  m.zsystem_mode = true;
  m.za20_enabled = true;
  m.zsystem_state = x86::zSysRunning;
  m.zcur_mode = x86::zProtectedMode;
  m.zcur_cpl = 0;
  m.zCR0 = 0x80000031 | (u32(t.alignment_mask) << 18);
  m.zCR2 = 0;
  m.zCR3 = PD;
  m.zCR4 = t.cr4;
  if (t.x87 || t.xcr0) {
    // FXSAVE and XSAVE both store the host's MXCSR_MASK in the image.
    static const u32 mask = [] {
      alignas(16) u8 image[512]{};
      asm volatile("fxsave %0" : "=m"(image));
      u32 mask;
      memcpy(&mask, image + 28, 4);
      return mask;
    }();
    m.zMXCSR_MASK = mask;
  }
  if (t.x87) {
    unsigned a, b, c, d;
    __cpuid_count(7, 0, a, b, c, d);
    m.zhas_fdp_excptn_only = (b >> 6) & 1;
  }
  if (t.xcr0) {
    m.zXCR0 = t.xcr0;
    Simd s = simd_inputs(t, fill);
    m.z__ldmxcsr(s.mxcsr);
    for (int i = 0; i < 8; i++) {
      m.zKREG.data[i] = s.k[i];
      x86::bytes_to_bits(&m.zZMM.data[i], s.zmm[i].data(), 64, 512);
    }
  }
  m.zEFER = t.star != 0;
  m.zRIP = ENTRY;
  m.zwrite_rflags(2);
  m.zRF = 0;
  if (t.nmi) {
    m.znmi_blocked = t.nmi->blocked;
    m.znmi_pending = t.nmi->pending;
  }
  m.zGDTR_base = GDT;
  m.zGDTR_limit = t.gdt_limit();
  m.zIDTR_base = IDT;
  m.zIDTR_limit = 2047;
  m.zTR = 24;
  m.zTR_base = TSS;
  m.zTR_limit = TSS_LIMIT;
  for (int i = 0; i < 16; i++) m.zGPR.data[i] = fill;
  m.zGPR.data[4] = ENTRY_SP;
  for (int i = 0; i < 6; i++) {
    bool cs = i == 1;
    auto &cache = m.zSegCache.data[i];
    m.zSegReg.data[i] = cs ? 8 : 16;
    cache.zseg_base = 0;
    cache.zseg_limit = 0xffffffff;
    cache.zseg_type = cs ? 0xb : 3;
    cache.zseg_s = 1;
    cache.zseg_dpl = 0;
    cache.zseg_present = 1;
    cache.zseg_db = 1;
    cache.zseg_l = 0;
    cache.zseg_g = 1;
  }
  // The externals keep the MSRs across models: set each.
  m.z__wrmsr(MSR_STAR, t.star);
  m.z__wrmsr(MSR_SYSENTER_CS, t.sysenter_cs);
  m.z__wrmsr(MSR_SYSENTER_ESP, t.sysenter_esp);
  m.z__wrmsr(MSR_SYSENTER_EIP, t.sysenter_eip);
  assert(m.phys_mem.init(MEM_SIZE));
  m.phys_mem.write_bytes(0, mem.data(), mem.size());
  for (unsigned n = 0; n < 1000; n++) {
    m.zstep(UNIT);
    if (m.zfault_pending || m.zsystem_state == x86::zSysHalted) break;
  }
  if (m.zfault_pending || m.zsystem_state != x86::zSysHalted) {
    fprintf(stderr, "%s: model did not reach monitor HLT (ip=%lx fault=%ld)\n",
            t.name.c_str(), u64(m.zRIP), long(m.zfault_vector));
    abort();
  }
  assert(m.zcur_mode == x86::zProtectedMode && m.zcur_cpl == 0);
  Result r;
  for (int i = 0; i < 8; i++) r.gpr[i] = m.zGPR.data[i];
  for (int i = 0; i < 6; i++) r.seg[i] = m.zSegReg.data[i];
  r.ip = m.zRIP;
  r.flags = m.zread_rflags(UNIT);
  r.cr2 = m.zCR2;
  r.nmi = {m.znmi_blocked, m.znmi_pending};
  if (t.xcr0) {
    r.simd.mxcsr = m.z__stmxcsr(UNIT);
    for (int i = 0; i < 8; i++) {
      r.simd.k[i] = m.zKREG.data[i];
      x86::bits_to_bytes(m.zZMM.data[i], r.simd.zmm[i].data(), 64);
    }
  }
  if (t.x87) {
    r.fpu.fcw = m.zx87_cw;
    r.fpu.fsw = m.zx87_sw;
    for (int i = 0; i < 8; i++) {
      if (((m.zx87_tw >> (2 * i)) & 3) != 3) r.fpu.ftwx |= 1 << i;
      int phys = ((r.fpu.fsw >> 11) + i) & 7;
      x86::bits_to_bytes(m.zx87_ST.data[phys], r.fpu.fpr[i], 10);
    }
  }
  r.mem.resize(MEM_SIZE);
  m.phys_mem.read_bytes(0, r.mem.data(), MEM_SIZE);
  m.model_fini();
  return r;
}

static void checked(int ret, const char *what) {
  if (ret < 0) { perror(what); exit(1); }
}

// Use the same guest CPUID for the tests and the installed VM.
static const kvm_cpuid2 &guest_cpuid() {
  static const Bytes data = [] {
    int fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    checked(fd, "open /dev/kvm");
    Bytes buf(sizeof(kvm_cpuid2) + 256 * sizeof(kvm_cpuid_entry2));
    auto *cpuid = reinterpret_cast<kvm_cpuid2 *>(buf.data());
    cpuid->nent = 256;
    checked(ioctl(fd, KVM_GET_SUPPORTED_CPUID, cpuid), "get CPUID");
    close(fd);
    return buf;
  }();
  return *reinterpret_cast<const kvm_cpuid2 *>(data.data());
}

static kvm_cpuid_entry2 leaf(u32 fn, u32 index = 0) {
  const auto &cpuid = guest_cpuid();
  for (unsigned i = 0; i < cpuid.nent; i++) {
    const auto &e = cpuid.entries[i];
    if (e.function == fn && e.index == index) return e;
  }
  return {};
}

// Standard-format XSAVE offsets for the eight vector registers visible
// with CS.L = 0 (SDM Vol. 1 §13.4.3). Transfer the same fields both ways.
static void transfer_simd(Bytes &xs, Simd &s, u32 xcr0, bool write) {
  auto transfer = [&](unsigned pos, void *reg, size_t n) {
    assert(pos + n <= xs.size());
    if (write) memcpy(xs.data() + pos, reg, n);
    else memcpy(reg, xs.data() + pos, n);
  };
  transfer(24, &s.mxcsr, 4);
  auto component = [&](unsigned id, unsigned start, unsigned bytes) {
    if (!(xcr0 & (1 << id))) return;
    unsigned pos = id == 1 ? 160 : leaf(0xd, id).ebx;
    assert(pos);
    for (int i = 0; i < 8; i++)
      transfer(pos + i * bytes, &s.zmm[i][start], bytes);
  };
  component(1, 0, 16);
  component(2, 16, 16);
  component(6, 32, 32);
  if (xcr0 & 0x20) transfer(leaf(0xd, 5).ebx, s.k.data(), sizeof(s.k));
}

class Kvm {
  int kvm, vm, cpu, run_size;
  u8 *mem;
  kvm_run *run;
  kvm_sregs reset_sregs{};
  kvm_vcpu_events reset_events{};
  kvm_xcrs reset_xcrs{};
  size_t xsave_size = sizeof(kvm_xsave);
  bool used = false;
public:
  Kvm() {
    kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    checked(kvm, "open /dev/kvm");
    vm = ioctl(kvm, KVM_CREATE_VM, 0);
    checked(vm, "create VM");
    mem = static_cast<u8 *>(mmap(nullptr, MEM_SIZE, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(mem != MAP_FAILED);
    kvm_userspace_memory_region region{};
    region.memory_size = MEM_SIZE;
    region.userspace_addr = reinterpret_cast<u64>(mem);
    checked(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region), "set memory");
    cpu = ioctl(vm, KVM_CREATE_VCPU, 0);
    checked(cpu, "create VCPU");
    checked(ioctl(cpu, KVM_SET_CPUID2, &guest_cpuid()), "set CPUID");
    run_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    checked(run_size, "get run size");
    run = static_cast<kvm_run *>(mmap(nullptr, run_size, PROT_READ | PROT_WRITE,
                                    MAP_SHARED, cpu, 0));
    assert(run != MAP_FAILED);
    checked(ioctl(cpu, KVM_GET_SREGS, &reset_sregs), "get initial sregs");
    checked(ioctl(cpu, KVM_GET_VCPU_EVENTS, &reset_events), "get initial events");
    if (ioctl(vm, KVM_CHECK_EXTENSION, KVM_CAP_XCRS) > 0) {
      checked(ioctl(cpu, KVM_GET_XCRS, &reset_xcrs), "get initial XCR0");
      int size = ioctl(vm, KVM_CHECK_EXTENSION, KVM_CAP_XSAVE2);
      xsave_size = std::max<int>(size, sizeof(kvm_xsave));
    }
  }
  ~Kvm() {
    munmap(run, run_size);
    munmap(mem, MEM_SIZE);
    close(cpu); close(vm); close(kvm);
  }
  Result execute(const Test &t, const Bytes &img, u32 fill) {
    // Every program exits at HLT. Drop the previous translations by
    // disabling paging before installing a new image at the same CR3.
    if (used) {
      checked(ioctl(cpu, KVM_SET_SREGS, &reset_sregs), "reset paging");
      checked(ioctl(cpu, KVM_SET_VCPU_EVENTS, &reset_events), "reset events");
    }
    used = true;
    if (t.nmi) {
      kvm_vcpu_events events = reset_events;
      events.flags |= KVM_VCPUEVENT_VALID_NMI_PENDING;
      events.nmi.masked = t.nmi->blocked;
      events.nmi.pending = t.nmi->pending;
      checked(ioctl(cpu, KVM_SET_VCPU_EVENTS, &events), "set NMI state");
    }
    memcpy(mem, img.data(), MEM_SIZE); // includes tables and accessed bits
    kvm_sregs s{};
    s.efer = t.star != 0;
    s.cr0 = 0x80000031 | (u32(t.alignment_mask) << 18);
    s.cr3 = PD;
    s.cr4 = t.cr4;
    s.apic_base = 0xfee00900;
    s.gdt.base = GDT; s.gdt.limit = t.gdt_limit();
    s.idt.base = IDT; s.idt.limit = 2047;
    s.cs = {.base=0, .limit=0xffffffff, .selector=8, .type=11,
            .present=1, .dpl=0, .db=1, .s=1, .l=0, .g=1};
    s.ds = s.es = s.ss = s.fs = s.gs = s.cs;
    s.ds.selector = s.es.selector = s.ss.selector = s.fs.selector = s.gs.selector = 16;
    s.ds.type = s.es.type = s.ss.type = s.fs.type = s.gs.type = 3;
    s.tr = {.base=TSS, .limit=TSS_LIMIT, .selector=24, .type=11, .present=1};
    s.ldt = {.type=2, .unusable=1};
    checked(ioctl(cpu, KVM_SET_SREGS, &s), "set sregs");
    Bytes xs;
    if (t.xcr0) {
      kvm_xcrs xcrs{};
      xcrs.nr_xcrs = 1;
      xcrs.xcrs[0].value = t.xcr0;
      checked(ioctl(cpu, KVM_SET_XCRS, &xcrs), "set XCR0");
      xs.resize(xsave_size);
      store<u16>(xs, 0, 0x037f);
      store<u64>(xs, 512, t.xcr0);
      Simd regs = simd_inputs(t, fill);
      transfer_simd(xs, regs, t.xcr0, true);
      checked(ioctl(cpu, KVM_SET_XSAVE, xs.data()), "set XSAVE");
    } else {
      if (reset_xcrs.nr_xcrs)
        checked(ioctl(cpu, KVM_SET_XCRS, &reset_xcrs), "reset XCR0");
      // Explicitly reset the x87 stack. An empty XSAVE image can leave it live.
      kvm_fpu fpu{};
      fpu.fcw = 0x037f;
      fpu.mxcsr = 0x1f80;
      checked(ioctl(cpu, KVM_SET_FPU, &fpu), "set FPU");
    }
    struct {
      kvm_msrs header;
      kvm_msr_entry entries[4];
    } msrs{};
    msrs.header.nmsrs = 4;
    msrs.entries[0] = {.index = MSR_SYSENTER_CS, .data = t.sysenter_cs};
    msrs.entries[1] = {.index = MSR_SYSENTER_ESP, .data = t.sysenter_esp};
    msrs.entries[2] = {.index = MSR_SYSENTER_EIP, .data = t.sysenter_eip};
    msrs.entries[3] = {.index = MSR_STAR, .data = t.star};
    if (ioctl(cpu, KVM_SET_MSRS, &msrs) != 4) {
      fprintf(stderr, "%s: KVM_SET_MSRS failed\n", t.name.c_str());
      abort();
    }
    kvm_regs regs{};
    regs.rax = regs.rbx = regs.rcx = regs.rdx = fill;
    regs.rsi = regs.rdi = regs.rbp = fill;
    regs.rsp = ENTRY_SP; regs.rip = ENTRY; regs.rflags = 2;
    checked(ioctl(cpu, KVM_SET_REGS, &regs), "set regs");
    for (;;) {
      int ret = ioctl(cpu, KVM_RUN, 0);
      if (ret < 0 && errno == EINTR) continue;
      checked(ret, "KVM_RUN");
      if (run->exit_reason == KVM_EXIT_HLT) break;
      if (run->exit_reason == KVM_EXIT_IO) {
        if (run->io.direction == KVM_EXIT_IO_IN)
          memset(reinterpret_cast<u8 *>(run) + run->io.data_offset, 0xff,
                 run->io.size * run->io.count);
        continue;
      }
      fprintf(stderr, "%s: unexpected KVM exit %u\n", t.name.c_str(), run->exit_reason);
      abort();
    }
    checked(ioctl(cpu, KVM_GET_REGS, &regs), "get regs");
    checked(ioctl(cpu, KVM_GET_SREGS, &s), "get sregs");
    Result r{{u32(regs.rax), u32(regs.rcx), u32(regs.rdx), u32(regs.rbx),
              u32(regs.rsp), u32(regs.rbp), u32(regs.rsi), u32(regs.rdi)},
             u32(regs.rip), u32(regs.rflags), u32(s.cr2),
             {s.es.selector, s.cs.selector, s.ss.selector, s.ds.selector,
              s.fs.selector, s.gs.selector}, Bytes(mem, mem + MEM_SIZE)};
    if (t.nmi) {
      kvm_vcpu_events events{};
      checked(ioctl(cpu, KVM_GET_VCPU_EVENTS, &events), "get NMI state");
      r.nmi = {bool(events.nmi.masked), bool(events.nmi.pending)};
    }
    if (t.x87) checked(ioctl(cpu, KVM_GET_FPU, &r.fpu), "get FPU");
    if (t.xcr0) {
      auto request = xs.size() > sizeof(kvm_xsave) ? KVM_GET_XSAVE2 : KVM_GET_XSAVE;
      checked(ioctl(cpu, request, xs.data()), "get XSAVE");
      transfer_simd(xs, r.simd, t.xcr0, false);
    }
    return r;
  }
};

// CR2 distinguishes the first inaccessible slot when the entire frame,
// or just the IP and CS pair, is on a missing page.
static void add_iret_fault_tests(std::vector<Test> &ts) {
  const bool amd = __builtin_cpu_is("amd");
  for (int size : {2, 4}) {
    Bytes op = size == 2 ? Bytes{0xcf} : Bytes{0x66, 0xcf};
    for (bool vm : {false, true}) for (bool flags_mapped : {false, true}) {
      Test t{std::format("{} iret{} missing {}",
                         vm ? "vm86" : "protected", size * 8,
                         flags_mapped ? "IP and CS" : "entire frame"), op};
      if (vm) t.flags |= 1 << 14; // VM86 takes precedence over NT.
      else t.flags &= ~VM_FLAG;
      t.vm86_frame = vm;
      t.sp = flags_mapped ? 0x1000 - 2 * size : 0x1000;
      t.patches.push_back({PT + (flags_mapped ? 0x30u : 0x31u) * 4, Bytes(4)});
      t.vector = 14;
      t.error = 4;
      ts.push_back(std::move(t));
    }

    for (bool vme : {false, true}) for (bool limit : {false, true}) {
      Test t{std::format("vm86 iret{} VME={} IOPL=0 #GP vs {}",
                         size * 8, vme, limit ? "#SS" : "#PF"), op};
      t.flags = VM_FLAG | 2;
      t.cr4 = vme;
      t.sp = limit ? 0xffff : 0x100;
      if (!limit) t.patches.push_back({PT + 0x30 * 4, Bytes(4)});
      t.vector = vme && (size == 2 || amd) ? (limit ? 12 : 14) : 13;
      if (t.vector == 14) t.error = 4;
      ts.push_back(std::move(t));
    }
  }

  // Leave both ESP and SS unmapped. Only Intel checks CS first.
  for (u8 cs : {0x23, 0x13}) {
    Test t{std::format("outer IRETD CS={:x} missing SS:ESP", cs), {}};
    t.flags &= ~VM_FLAG;
    t.vm86_frame = false;
    t.patches.push_back({ENTRY, {0xbc, 0xf4, 0xaf, 0, 0, 0xcf}});
    t.patches.push_back({0xaff4, {0, 1, 0, 0, cs, 0, 0, 0, 2, 0, 0, 0}});
    t.patches.push_back({PT + 0xb * 4, Bytes(4)});
    t.vector = cs == 0x23 || amd ? 14 : 13;
    if (t.vector == 13) t.error = 0x10;
    ts.push_back(std::move(t));
  }
}

// Whether KVM virtualizes NMI blocking with the AMD vNMI feature, as
// opposed to tracking it in software.
static bool kvm_amd_vnmi() {
  char c = 'N';
  if (FILE *f = fopen("/sys/module/kvm_amd/parameters/vnmi", "r")) {
    c = char(fgetc(f));
    fclose(f);
  }
  return c == 'Y' || c == '1';
}

// Start in the monitor with NMI delivery blocked. A pending request
// makes the point at which an IRET unblocks NMIs visible in the saved IP.
static void add_iret_nmi_tests(std::vector<Test> &ts) {
  for (bool pending : {false, true}) {
    auto add = [&](Test t, unsigned vector, bool unblocks, bool vm = false) {
      t.name += pending ? " pending NMI" : " blocked NMI";
      t.nmi = Nmi{true, pending};
      t.vector = pending && unblocks ? 2 : vector;
      t.vm86_frame = vm;
      ts.push_back(std::move(t));
    };
    Test vm{"IRETD to VM86", {}};
    vm.flags |= 1 << 14; // NT in the image must not cause a task return.
    add(vm, 3, true, true);
    Test user{"IRETD outer", {}};
    user.flags &= ~VM_FLAG;
    add(user, 3, true);

    // #GP and a contributory fault entering its handler. Intel unblocks
    // before the first exception, AMD keeps the request pending. Without
    // vNMI, KVM on AMD tracks NMI blocking itself: it unblocks once RIP
    // moves past an intercepted IRET, even to a fault handler, and leaks
    // the TF of its NMI-window single step into the exception frame.
    user.name = "IRETD null CS";
    user.model_only = __builtin_cpu_is("amd") && !kvm_amd_vnmi();
    user.patches.push_back({ENTRY_SP + 4, Bytes(4)});
    add(user, 13, !__builtin_cpu_is("amd"));
    user.name += " absent #GP gate";
    user.patches.push_back({IDT + 13 * 8 + 5, {0x6e}});
    add(user, 8, !__builtin_cpu_is("amd"));

    Test lock{"LOCK IRETD", {}};
    lock.patches.push_back({ENTRY, {0xf0, 0xcf}});
    add(lock, 6, false); // decode fault before IRET starts
  }

  // INT 2 and a true NMI reach the same gate. Only the latter blocks NMIs.
  for (bool pending : {false, true}) {
    Test t{pending ? "NMI with IF clear" : "INT 2", {}};
    t.patches.push_back({ENTRY, {0xcd, 2}});
    t.nmi = Nmi{false, pending};
    t.vm86_frame = false;
    t.vector = 2;
    ts.push_back(std::move(t));
  }
}

// CS.D=0. An immediate byte count can carry out of SP even if every
// stack access fits. The monitor compares the saved ESP including bits
// 31:16 after the target INT3 or a fault at the RET itself.
// The selector occupies two bytes of a dword slot. Emerald Rapids
// skips the padding while Zen 4 checks every byte of the slot.
static void add_iret_boundary_tests(std::vector<Test> &ts) {
  const int read = __builtin_cpu_is("amd") ? 4 : 2;
  for (bool vm : {false, true}) {
    const char *mode = vm ? "vm86" : "protected16";
    for (int n = 1; n <= 4; ++n) {
      // A 16-bit stack pointer can wrap past the padding of CS.
      Test t{std::format("{} iretd last {} CS bytes", mode, n), {0x66, 0xcf}};
      if (!vm) t.flags &= ~VM_FLAG;
      t.vm86_frame = vm;
      t.vector = n < read ? 12 : 3;
      t.sp = 0x10000 - 4 - n;
      u32 frame[] = {0x400, vm ? 0x2000u : 0x23u, 0x202};
      for (unsigned i = 0; i < sizeof(frame); ++i)
        t.patches.push_back({VM_STACK + u16(t.sp + i), {u8(frame[i / 4] >> (8 * (i % 4)))}});
      t.patches.push_back({VM_CODE + 0x400, {0xcc}});
      ts.push_back(std::move(t));

      // End the monitor's return frame at an unmapped page in SS
      // (protected mode) or GS (virtual-8086 entry).
      Test outer{std::format("iretd to {} last {} selector bytes", mode, n), {0xcc}};
      if (!vm) outer.flags &= ~VM_FLAG;
      // VM86 entry reads all four bytes of GS on both CPUs.
      const int outer_read = vm ? 4 : read;
      outer.vm86_frame = vm && n >= outer_read;
      outer.vector = n < outer_read ? 14 : 3;
      u32 top = 0xb000 - n - (vm ? 32 : 16);
      outer.patches.push_back({ENTRY, {0xbc, u8(top), u8(top >> 8), 0, 0, 0xcf}});
      Bytes image(vm ? 36 : 20);
      store<u32>(image, 0, outer.ip);
      store<u32>(image, 4, vm ? 0x2000 : 0x23);
      store<u32>(image, 8, outer.flags);
      store<u32>(image, 12, outer.sp);
      store<u32>(image, 16, vm ? 0x3000 : 0x2b);
      if (vm) for (int i = 0; i < 4; ++i) store<u32>(image, 20 + 4 * i, (i + 4) << 12);
      outer.patches.push_back({top, std::move(image)});
      outer.patches.push_back({PT + 0xb * 4, Bytes(4)});
      ts.push_back(std::move(outer));
    }
  }
}

// Enter ring 1 on a new stack with n bytes above a missing page.
// The ring-0 #PF handler leaves the partially built ring-1 frame intact.
static void add_gate_tests(std::vector<Test> &ts, bool rf_probe) {
  for (bool call : {false, true}) for (unsigned size : {2, 4}) {
    const unsigned frame = (call ? 4 : 5) * size;
    auto add = [&](unsigned n, u8 code_access, bool bad_offset) {
      Test t{std::format("protected16 {} gate{} {} mapped bytes", call ? "call" : "int",
                         8 * size, n),
             call ? Bytes{0x9a, 0, 0, 0x43, 0} : Bytes{0xcd, 0x80}};
      t.flags &= ~VM_FLAG;
      t.vm86_frame = false;
      t.ring1_gate = true;
      if (bad_offset) {
        t.name += std::format(" past CS limit access={:02x}", code_access);
        t.vector = 13;
      }
      if (n < frame) {
        t.vector = 14;
        t.error = 2;
      }
      auto patch = [&](u32 address, auto value) {
        Bytes bytes(sizeof(value));
        store(bytes, 0, value);
        t.patches.push_back({address, std::move(bytes)});
      };
      u64 access = (call ? 0xe4 : 0xe6) | (size == 4 ? 8 : 0);
      patch(call ? GDT + 64 : IDT + 0x80 * 8, 0x00300400ULL | (access << 40));
      patch(GDT + 48, descriptor(VM_CODE, bad_offset ? 0x1ff : 0xffff, code_access, 0));
      patch(GDT + 56, descriptor(0x40000, 0xffff, 0xb3, 4));
      patch(TSS + 12, u32(0x1000 + n));
      patch(TSS + 16, u16(0x39));
      patch(VM_CODE + 0x400, u8(0xcc));
      patch(PT + 0x40 * 4, u32(0));
      t.patches.push_back({0x41000, Bytes(frame, 0x5a)});
      ts.push_back(std::move(t));
    };
    if (rf_probe) {
      // Compare the entire ring-0 exception frame. On Zen 4 the RF
      // image for rejecting SS1 differs from faults on a valid SS1.
      auto fault = [&](const char *name, u8 sel, u8 access, unsigned vector) {
        add(frame, 0xbb, false);
        auto &t = ts.back();
        t.name += std::string(" SS1 ") + name;
        t.invalid_ss1 = true;
        t.patches.push_back({TSS + 16, {sel}});
        t.patches.push_back({GDT + 56 + 5, {access}});
        t.vector = vector;
        t.error = sel & ~3U;
      };
      fault("null", 0, 0xb3, 10);
      fault("outside GDT", 0x51, 0xb3, 10);
      fault("RPL", 0x38, 0xb3, 10);
      fault("read only", 0x39, 0xb1, 10);
      fault("absent", 0x39, 0x33, 12);
      fault("limit", 0x39, 0xb3, 12);
      ts.back().invalid_ss1 = false;
      ts.back().patches.push_back({GDT + 56, {0xff, 0x0f}});
      continue;
    }
    for (unsigned n = 0; n <= frame; ++n) add(n, 0xbb, false);
    // #PF on either end of the new frame precedes a target #GP.
    for (unsigned n : {0U, frame - 1, frame}) add(n, 0xbb, true);
    add(frame, 0xfb, true); // same privilege
    add(frame, 0xbf, true); // conforming
    if (!call) continue;

    // Three slots distinguish copying in reverse order from first
    // reading every argument. Exercise the maximum count as well.
    for (bool big : {false, true}) for (unsigned count : {3, 31}) {
      const unsigned total = (4 + count) * size;
      const unsigned read_error = __builtin_cpu_is("amd") ? 0 : 4;
      auto args = [&](const char *name, unsigned n, u32 sp, unsigned page, unsigned vector,
                      unsigned error = 0, bool supervisor = false) {
        add(n, 0xbb, false);
        auto &t = ts.back();
        t.name += std::format(" {} parameters SS.B={} {}", count, big, name);
        t.vector = vector;
        t.error = error;
        t.user_stack32 = big;
        t.sp = sp;
        t.patches.push_back({GDT + 64 + 4, {u8(count)}});
        if (page) {
          Bytes pte(4);
          if (supervisor) store<u32>(pte, 0, page * 4096 | 3);
          t.patches.push_back({PT + page * 4, std::move(pte)});
        }
        for (unsigned i = 0; i < (count + 1) * size; ++i)
          t.patches.push_back({VM_STACK + u16(sp + i), {u8(i + 1)}});
        t.patches.push_back({0x41000, Bytes(total, 0x5a)});
      };
      u32 sp = 0x2000 - size;
      args("all mapped", total, sp, 0, 3);
      args("low page missing", total, sp, 0x31, 14, read_error);
      args("high page missing", total, sp, 0x32, 14, read_error);
      args("supervisor source", total, sp, 0x32, read_error ? 14 : 3,
           read_error ? 5 : 0, true);
      args("missing old and new stacks", 0, sp, 0x32, 14, 2);
      args("only SS and SP fit", 2 * size, sp, 0x32, 14, read_error);
      args("one parameter fits", 3 * size, sp, 0x31, 14, 2);
      args("wrap between slots", total, 0x10000 - size, 0, big ? 12 : 3);
      args("straddle the limit", total, 0xffff, 0, 12);
    }
  }
}

// CALL and JMP name selector 33h. INT uses IDT entry 80h. A task
// gate in either table names the GDT entry at 38h. Distinct error
// codes identify the descriptor that failed.
static void add_task_tests(std::vector<Test> &ts, bool short_tss) {
  enum Op { Call16, Call32, Jmp16, Jmp32, Int, VmInt };
  for (Op op : {Call16, Call32, Jmp16, Jmp32, Int, VmInt}) {
    bool call = op == Call16 || op == Call32;
    bool wide = op == Call32 || op == Jmp32;
    bool interrupt = op == Int || op == VmInt;
    const u32 outer = interrupt ? 0x402 : 0x30;
    auto add = [&](const char *name, u8 access, u16 target, u8 attr, u32 vec, u32 error,
                   u16 limit = 0x67) {
      Test t{std::format("{} task {}", interrupt ? (op == VmInt ? "vm86 INT" : "INT") :
                           call ? (wide ? "CALL32" : "CALL16") : (wide ? "JMP32" : "JMP16"), name), {}};
      t.vm86_frame = op == VmInt;
      if (!t.vm86_frame) t.flags &= ~VM_FLAG;
      t.ring1_gate = true; // Make GDT[7] accessible.
      if (interrupt) {
        t.code = {0xcd, 0x80};
      } else {
        if (wide) t.code.push_back(0x66);
        t.code.push_back(call ? 0x9a : 0xea);
        t.code.insert(t.code.end(), wide ? 4 : 2, 0xff);
        t.code.insert(t.code.end(), {0x33, 0});
      }
      t.vector = vec;
      t.error = error;
      Bytes entry(8);
      store<u64>(entry, 0, target ? ((u64(access) << 40) | (u64(target) << 16))
                                  : descriptor(0x50000, limit, access, 0));
      t.patches.push_back({interrupt ? IDT + 0x80 * 8 : GDT + 48, entry});
      store<u64>(entry, 0, descriptor(0x50000, limit, attr, 0));
      t.patches.push_back({GDT + 56, std::move(entry)});
      ts.push_back(std::move(t));
    };
    if (short_tss) {
      if (!interrupt) {
        add("short16 direct", 0xe1, 0, 0, 10, outer, 0x2a);
        add("short32 direct", 0xe9, 0, 0, 10, outer, 0x66);
      }
      add("short16 target", 0xe5, 0x39, 0x81, 10, 0x38, 0x2a);
      add("short32 target", 0xe5, 0x3b, 0x89, 10, 0x38, 0x66);
      continue;
    }
    add("absent gate", 0x65, 0x3b, 0x09, 11, outer);
    add("gate DPL", 0x45, 0x3b, 0x09, 13, outer);
    add("gate DPL present", 0xc5, 0x3b, 0x09, 13, outer);
    add("null selector", 0xe5, 3, 0, 13, 0);
    add("local selector", 0xe5, 0x3f, 0, 13, 0x3c);
    add("outside GDT", 0xe5, 0x4a, 0, 13, 0x48);
    add("code target", 0xe5, 0x39, 0xfb, 13, 0x38);
    add("gate target", 0xe5, 0x38, 0xe5, 13, 0x38);
    add("busy16 target", 0xe5, 0x39, 0x83, 13, 0x38);
    add("busy32 target", 0xe5, 0x3b, 0x8b, 13, 0x38);
    add("absent16 target", 0xe5, 0x38, 0x01, 11, 0x38);
    add("absent32 target", 0xe5, 0x3b, 0x09, 11, 0x38);
    if (!interrupt) {
      add("absent16 direct", 0x61, 0, 0, 11, outer);
      add("absent32 direct", 0x69, 0, 0, 11, outer);
      add("busy16 direct", 0xe3, 0, 0, 13, outer);
      add("busy32 direct", 0xeb, 0, 0, 13, outer);
      add("direct DPL", 0x49, 0, 0, 13, outer);
    }
  }
}

static void add_return_tests(std::vector<Test> &ts) {
  const bool amd = __builtin_cpu_is("amd");
  for (bool vm86 : {false, true}) for (bool big : {false, true}) {
    if (vm86 && big) continue;
    for (bool far : {false, true}) for (bool wide : {false, true}) {
      int n = wide ? 4 : 2;
      auto add = [&](std::string name, int adjust, unsigned vector = 3, u16 sp = 0xff00,
                     u32 ip = 0x400, int cs = -1, int length = 0) {
        const auto tag = std::format("{} SS.B={} {}{} ", vm86 ? "vm86" : "protected16",
                                     big, far ? "retf" : "ret", n * 8);
        Test t{tag + name, {}};
        if (!vm86) {
          t.flags &= ~VM_FLAG;
          t.vm86_frame = false;
        }
        t.vector = vector;
        t.user_stack32 = big;
        t.sp = big ? sp : 0x12340000 | sp;
        if (wide) t.code.push_back(0x66);
        t.code.push_back((far ? 0xca : 0xc2) + (adjust < 0));
        if (adjust >= 0) t.code.insert(t.code.end(), {u8(adjust), u8(adjust >> 8)});
        if (length) t.code.insert(t.code.begin(), length - t.code.size(), 0x67);
        auto slot = [&](u16 pos, u32 val) {
          Bytes bytes(n);
          for (int i = 0; i < n; i++) bytes[i] = val >> (8 * i);
          t.patches.push_back({VM_STACK + pos, std::move(bytes)});
        };
        slot(sp, ip);
        if (far) slot(sp + n, cs >= 0 ? cs : vm86 ? VM_CODE >> 4 : 0x23);
        t.patches.push_back({VM_CODE + 0x400, {0xcc}});
        ts.push_back(std::move(t));
      };
      add("plain", -1);
      add("imm carries", 0x200);
      add("imm ffff", 0xffff);
      add("last slot", -1, 3, -(far ? 2 : 1) * n);
      // Intel reads only the low word in the final CS slot.
      add("short frame", -1, far && wide && !amd ? 3 : 12, 1 - (far ? 2 : 1) * n);
      add("15 bytes bad stack", 4, 12, 0xffff, 0x400, -1, 15);
      add("16 bytes bad stack", 4, 13, 0xffff, 0x400, -1, 16);
      if (far) {
        add("selector wraps", -1, big ? 12 : 3, -n);
        if (wide) {
          add("two bytes of selector", -1, amd ? 12 : 3, -n - 2);
          add("one byte of selector", -1, 12, -n - 1);
        }
      }
      if (wide) add("past code limit", 8, 13, 0xff00, 0x10000);
      if (far && !vm86) {
        // Zen 4 reads outer SP/SS before rejecting a lower RPL.
        const unsigned bad_rpl = big && amd ? 12 : 13;
        add("null CS", 0x200, bad_rpl, 0xff00, 0x400, 0);
        add("null CS no imm", -1, 13, 0xff00, 0x400, 0);
        add("null CS exact end", -1, bad_rpl, -(2 * n), 0x400, 0);
        add("null CS RPL3", 0x200, 13, 0xff00, 0x400, 3);
        add("data CS RPL0", 0x200, bad_rpl, 0xff00, 0x400, 0x28);
        if (bad_rpl == 13) ts.back().error = 0x28;
        add("data CS RPL3", 0x200, 13, 0xff00, 0x400, 0x2b);
        ts.back().error = 0x28;
        add("data CS", -1, 13, 0xff00, 0x400, 0x2b);
        ts.back().error = 0x28;
      }
    }
  }
}

// CS.D=0. Use the last four bytes of SS to avoid relying on DS after
// IRETD. The register and memory sources have the same initial bytes.
static void add_compare_tests(std::vector<Test> &ts) {
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vector = 3) {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.patches.push_back({VM_STACK + 0xfffc, {0x80,0x7f,0xff,0x7f}});
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    for (int bits : {8, 16, 32}) {
      bool byte = bits == 8;
      auto encode = [&](Bytes opcode, bool mem, int imm = 0) {
        Bytes code = {0x66,0xb8,0x7f,0x80,0,0x80,     // mov eax,8000807fh
                      0x66,0xb9,0x80,0x7f,0xff,0x7f}; // mov ecx,7fff7f80h
        if (bits == 32) code.push_back(0x66);
        if (mem) code.push_back(0x36);
        code.insert(code.end(), opcode.begin(), opcode.end());
        if (mem) code.insert(code.end(), {0xfc,0xff});
        code.insert(code.end(), imm, 0x80);
        return code;
      };
      add("cmp acc" + std::to_string(bits) + ",imm",
          encode({u8(byte ? 0x3c : 0x3d)}, false, bits / 8));
      for (bool mem : {false, true}) {
        std::string rm = (mem ? "m" : "r") + std::to_string(bits);
        u8 modrm = mem ? 0x06 : 0xc1; // SS:[fffch] or CL/CX/ECX
        add("cmp acc," + rm, encode({u8(byte ? 0x3a : 0x3b), modrm}, mem));
        add("cmp " + rm + ",acc", encode({u8(byte ? 0x38 : 0x39), modrm}, mem));
        add("cmp " + rm + ",imm",
            encode({u8(byte ? 0x80 : 0x81), u8(0x38 | modrm)}, mem, bits / 8));
        add("cmp " + rm + (byte ? ",imm8 alias" : ",imm8"),
            encode({u8(byte ? 0x82 : 0x83), u8(0x38 | modrm)}, mem, 1));
        if (!byte)
          for (int cc = 0; cc < 16; cc++)
            add("cmov cc=" + std::to_string(cc) + " " + rm,
                encode({0x0f, u8(0x40 + cc), modrm}, mem));
      }
    }
    // Clear ZF. A false CMOVE still reads a word across the SS limit.
    add("cmove false #SS", {0xb8,0,0, 0x3d,1,0, 0x36,0x0f,0x44,0x06,0xff,0xff}, 12);
    add("cmp #SS", {0x36,0x39,0x06,0xff,0xff}, 12);
    add("lock cmp #UD", {0xf0,0x36,0x39,0x06,0xff,0xff}, 6);
    add("cmpoxadd #UD", {0xc4,0xe2,0x71,0xe0,0x06,0,0}, 6);
  }
}

// INT3 captures FLAGS in the monitor frame and the live state. Where an
// instruction leaves flags undefined, clear just those bits in the guest
// before INT3. Both complete frames and all registers are still compared.
static void clear_undefined_flags(Test &t, u16 bits) {
  assert(!(bits & ~ARITH));
  u16 keep = ~bits;
  t.code.insert(t.code.end(), {
      0x55, 0x9c, 0x89, 0xe5,                  // push bp; pushf; mov bp,sp
      0x81, 0x66, 0, u8(keep), u8(keep >> 8),  // and word [bp],keep
      0x9d, 0x5d});                            // popf; pop bp
}

// A ModR/M address past the end of CS can fault even when the data
// operand would be ignored. Use a second, missing page as well so
// CR2 distinguishes the fetch fault from any data access.
static void add_test_and_ud_tests(std::vector<Test> &ts, bool model_only) {
  for (bool vm86 : {false, true}) {
    auto add = [&](std::string name, Bytes code, unsigned vec = 3) -> Test & {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + "test/ud " + name,
             std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vec;
      return ts.emplace_back(std::move(t));
    };
    // Reserved VEX maps, with the fragment ending at CS.limit.
    // Map 5 opcode 80 uses the default 16-bit displacement on Xeon
    // even with 66h. Zen 4 treats the byte after 80 as ModR/M.
    auto reserved = [&](std::string name, Bytes code, bool more) {
      u16 start = 0x10000 - code.size();
      add("reserved VEX " + name, std::move(code), more ? 13 : 6).ip = start;
    };
    bool amd = __builtin_cpu_is("amd");
    reserved("map 0", {0xc4,0xe0}, amd);
    reserved("map 4 LOCK", {0xf0,0xc4,0xe4,0x7a}, amd);
    reserved("map 5 rel16", {0x66,0xc4,0xe5,0x79,0x80,0xc3}, !amd);
    reserved("map 5 complete", {0x66,0xc4,0xe5,0x79,0x80,0xc3,0}, false);
    reserved("map 6 disp16", {0xc4,0xe6,0x7a,0xf6,6,0}, true);
    reserved("map 6 address override", {0x67,0xc4,0xe6,0x7a,0xf6,6}, false);
    reserved("map 11 imm8", {0xc4,0xeb,0x7a,0xf6,6,0,0}, !amd);
    for (int size : {1, 2, 4}) {
      for (bool count : {false, true}) {
        if (count && (size == 1 || (!model_only && !(leaf(7).ebx & 8)))) continue;
        for (bool over : {false, true}) for (u32 value : {0u, 1u, 0x80008080u}) {
          if (over && (size == 1 || value != 0)) continue;
          u16 addr = 0x10000 - size + over;
          Bytes code{0x66,0xb8,0x81,0x80,0,0x80,0x36}; // mov eax,80008081h; SS:
          if (size == 4) code.push_back(0x66);
          if (count) code.insert(code.end(), {0xf3,0x0f,0xbc});
          else code.push_back(size == 1 ? 0x84 : 0x85);
          code.insert(code.end(), {0x06,u8(addr),0xff});
          auto name = std::format("{} {} x={:x} over={}", count ? "tzcnt" : "test",
                                  size * 8, value, over);
          auto &t = add(name, code, over ? 12 : 3);
          Bytes data(size);
          memcpy(data.data(), &value, size);
          t.patches.push_back({VM_STACK + addr, data});
          if (!over) clear_undefined_flags(t, count ? 0x894 : 0x10);
        }
      }
    }
    if (!vm86) {
      // DS is null after IRETD. CS is readable and the data page is
      // read-only as well. TEST has no memory write or write check.
      add("test null DS", {0x85,0x06,0,0x10}, 13);
      for (bool imm : {true, false}) {
        Bytes code = {0x2e,u8(imm ? 0xf7 : 0x85),0x06,0,0x10};
        if (imm) code.insert(code.end(), {0x01,0x80});
        auto &t = add(imm ? "test CS imm" : "test CS reg", code);
        constexpr u32 addr = VM_CODE + 0x1000;
        t.patches.push_back({PT + (addr >> 12) * 4, {5,u8(addr >> 8),u8(addr >> 16),0}});
        t.patches.push_back({addr, {0x81,0x80}});
        clear_undefined_flags(t, 0x10);
      }
    }
    auto boundary = [&](std::string name, Bytes code, bool incomplete) {
      for (bool page : {false, true}) {
        auto &t = add(name + (page ? " page" : " limit"), code, incomplete ? (page ? 14 : 13) : 6);
        t.ip = (page ? 0x1000 : 0x10000) - code.size();
        if (page) {
          t.patches.push_back({PT + ((VM_CODE >> 12) + 1) * 4, Bytes(4)});
          if (incomplete) t.error = 4;
        }
      }
    };
    for (u8 op : {0xff, 0xb9}) {
      std::string name = op == 0xff ? "ud0" : "ud1";
      bool intel = !__builtin_cpu_is("amd");
      boundary(name + " ModRM", {0x0f,op}, intel);
      boundary(name + " disp16", {0x0f,op,0x06,0xff}, intel);
      boundary(name + " SIB", {0x67,0x0f,op,0x04}, intel);
      boundary(name + " invalid data", {0x36,0x0f,op,0x06,0xff,0xff}, false);
    }
    boundary("ud2", {0x0f,0x0b}, false);
    // Missing and conflicting mandatory prefixes do not suppress
    // instruction fetch. The complete form must not touch SS:FFFF.
    boundary("WRUSS missing 66 disp16", {0x36,0x0f,0x38,0xf5,0x06,0xff}, true);
    boundary("WRUSS missing 66 complete", {0x36,0x0f,0x38,0xf5,0x06,0xff,0xff}, false);
    boundary("WRUSS 66 F2 SIB", {0x67,0x66,0xf2,0x0f,0x38,0xf5,0x04}, true);
    boundary("LOCK PALIGNR imm8", {0xf0,0x0f,0x3a,0x0f,0xc1}, true);
    // The ordinary immediate fetch must obey CS.limit too. With
    // LOCK, a complete TEST ending at the limit still faults #UD.
    boundary("TEST imm16", {0xa9,0xff}, true);
    boundary("LOCK TEST complete", {0xf0,0xa9,0xff,0xff}, false);
    boundary("LOCK TEST", {0xf0,0xf7,0x06,0x00,0x01,0xff}, true);
    boundary("LOCK TZCNT", {0xf0,0xf3,0x0f,0xbc,0x06}, true);
  }
}

// Operand, address and stack sizes are independent in 16-bit code.
static void add_legacy_size_tests(std::vector<Test> &ts, bool model_only) {
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vec = 3) -> Test & {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vec;
      ts.push_back(std::move(t));
      return ts.back();
    };
    add("xadd ax,ax", {0xb8,0x80,0x80, 0x0f,0xc1,0xc0});
    add("xchg ax,cx", {0xb8,0xff,0x7f, 0x91});
    add("xchg ss limit", {0x36,0x87,0x06,0xff,0xff}, 12);
    // ff81h + ffh wraps to 80h with 16-bit addressing. With 67h
    // the same sum is outside the stack segment.
    add("xlat bx wrap", {0xbb,0x81,0xff, 0xb0,0xff, 0x36,0xd7})
        .patches.push_back({VM_STACK + 0x80, {0x5a}});
    add("xlat ebx ss limit", {0x66,0xbb,0x81,0xff,0,0, 0xb0,0xff, 0x36,0x67,0xd7}, 12);
    clear_undefined_flags(add("xor ax,-128", {0xb8,0,0x80, 0x83,0xf0,0x80}), 0x10);
    add("lahf", {0x9f});
    add("sahf", {0xb4, 0x69, 0x9e});
    add("sahf lock", {0xf0, 0x9e}, 6);
    add("salc", {0xb0, 0x81, 0xd6});
    add("salc lock", {0xf0, 0xd6}, 6);
    add("sbb ax,-1", {0xb8,0,0x80, 0x83,0xd8,0xff});
    add("sbb al,-1 alias", {0xb0,0x80, 0x82,0xd8,0xff});
    add("sbb locked word at SS limit", {0xf0,0x36,0x83,0x1e,0xfe,0xff,1})
        .patches.push_back({VM_STACK + 0xfffe, {0,0x80}});
    add("sbb locked dword over SS limit", {0xf0,0x36,0x66,0x83,0x1e,0xfe,0xff,1}, 12);
    if (!vm86) add("setcc read-only CS", {0x2e, 0x0f, 0x92, 0x06, 0, 4}, 13);
    for (u8 op = 0x90; op <= 0x9f; ++op) {
      add(std::format("setcc {:02x} dh", op), {0x0f,op,0xfe});
      add(std::format("setcc {:02x} ss:[ffff]", op), {0x36,0x0f,op,0x3e,0xff,0xff})
          .patches.push_back({VM_STACK + 0xffff, {0xa5}});
    }
    // SUB in 16-bit code. Use SS:[DI] for memory and CX for
    // r/m registers, with distinct dwords in EAX and the r/m source.
    for (int width : {8, 16, 32}) {
      auto sub = [&](u8 op, bool mem, int rm, int immediate = 0) {
        Bytes code = {0x66,0xb8,0,0x80,0,0x80, 0x66,0xb9,0x7f,0,0xff,0x7f};
        if (mem) code.insert(code.end(), {0xbf,0,4, 0x36});
        if (width == 32) code.push_back(0x66);
        code.push_back(op);
        if (rm >= 0) code.push_back(rm);
        for (int i = 0; i < immediate; i++) code.push_back(0x89abcdefu >> (8 * i));
        auto &t = add(std::format("sub {} {:02x} {}", width, op, mem ? "mem" : "reg"),
                      std::move(code));
        if (mem) t.patches.push_back({VM_STACK + 0x400, {0x7f,0,0xff,0x7f}});
      };
      sub(width == 8 ? 0x2c : 0x2d, false, -1, width / 8);
      for (bool mem : {false, true}) {
        u8 rm = mem ? 5 : 0xc1;
        sub(width == 8 ? 0x28 : 0x29, mem, rm);
        sub(width == 8 ? 0x2a : 0x2b, mem, rm);
        sub(width == 8 ? 0x80 : 0x81, mem, rm | 0x28, width / 8);
        sub(width == 8 ? 0x82 : 0x83, mem, rm | 0x28, 1);
      }
    }
    add("sub locked word at SS limit", {0xf0,0x36,0x83,0x2e,0xfe,0xff,1})
        .patches.push_back({VM_STACK + 0xfffe, {0,0x80}});
    add("sub locked dword over SS limit", {0xf0,0x36,0x66,0x83,0x2e,0xfe,0xff,1}, 12);
    add("lea ax,[bx+si]", {0xbb,0xf0,0xff, 0xbe,0x23,1, 0x8d,0});
    add("lea eax,[disp16]", {0x66,0x8d,6,0xfe,0xff});
    add("lea ax,[disp32]", {0x67,0x8d,5,0x45,0x23,1,0});
    add("lea eax,[disp32]", {0x67,0x66,0x8d,5,0x45,0x23,1,0});
    add("lock add ss:[0400],ax", {0xf0,0x36,0x01,6,0,4});
    add("lock add cx,ax", {0xf0,0x01,0xc1}, 6);
    add("mov eax,cr0 #GP", {0x0f,0x20,0xc0}, 13);
    add("mov cr2,eax #GP", {0x0f,0x22,0xd0}, 13);

    // SS.B selects the source of the stack offset. The operand size
    // controls the pop. A word can end at FFFFh, a dword would cross.
    for (bool wide : {false, true}) {
      for (bool stack32 : {false, true}) {
        if (vm86 && stack32) continue;
        Bytes code = {0x66,0xbd,0xfc,0xff,0,u8(stack32 ? 0 : 0x12)};
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {0x67,0xc9});
        auto &t = add(std::format("leave o{} ss{}", wide ? 32 : 16, stack32 ? 32 : 16), code);
        t.user_stack32 = stack32;
        t.patches.push_back({VM_STACK + 0xfffc, {0x33,0x44,0x55,0x66}});
      }
      if (model_only || (leaf(0x80000001).ecx & (1u << 5))) {
        for (bool mem : {false, true}) {
          Bytes code = {0x66,0xb9,0x80,0,0,1};
          if (wide) code.push_back(0x66);
          if (mem) code.push_back(0x36);
          code.insert(code.end(), {0xf3,0x0f,0xbd,u8(mem ? 6 : 0xc1)});
          if (mem) code.insert(code.end(), {0xfc,0xff});
          auto &t = add(std::format("lzcnt{} {}", wide ? 32 : 16, mem ? "memory" : "reg"), code);
          t.patches.push_back({VM_STACK + 0xfffc, {0x80,0,0,1}});
          clear_undefined_flags(t, ARITH & ~0x41); // only ZF and CF are defined
        }
      }
    }
    add("leave word ss:fffe", {0xbd,0xfe,0xff, 0xc9});
    add("leave dword ss:fffe #SS", {0xbd,0xfe,0xff, 0x66,0xc9}, 12);

    // SS.B is clear. A dword slot at FFFEh wraps SP between
    // instructions. Intel accesses the low word, AMD the whole slot.
    unsigned seg_vector = __builtin_cpu_is("amd") ? 12 : 3;
    auto &sel = add("pop ds dword at fffe", {0x66,0x1f}, seg_vector);
    sel.sp = 0x1234fffe;
    sel.patches.push_back({VM_STACK + 0xfffe, {0x2b,0}});
    add("push ss dword at fffe", {0x66,0x16}, seg_vector).sp = 0x12340002;

    // SS.B=0 wraps SP before POP computes the destination with
    // 32-bit addressing. A nonzero upper half of ESP survives.
    for (int n : {2, 4}) {
      for (u8 hi : {0, 1}) {
        Bytes code = {0x66,0xbc,u8(-n),0xff,hi,0, 0x67};
        if (n == 4) code.push_back(0x66);
        code.insert(code.end(), {0x8f,4,0x24});
        auto &t = add(std::format("pop{} [esp] wrap hi={}", 8 * n, hi), code, hi ? 12 : 3);
        t.patches.push_back({VM_STACK + 0x10000 - n, {1,0x23,0x45,0x67}});
      }
    }

    for (int n : {2, 4}) {
      // The stack wraps between POPA reads. A read straddling
      // FFFFh faults, even for the discarded SP image.
      Bytes all = n == 2 ? Bytes{0x61} : Bytes{0x66,0x61};
      for (int left : {3 * n, 4 * n - 1}) {
        auto &t = add(std::format("popa{} left {}", 8 * n, left), all, left % n ? 12 : 3);
        t.sp = 0x12350000 - left;
        t.patches.push_back({VM_STACK + 0xffc0, Bytes(64, 0x23)});
        t.patches.push_back({VM_STACK, Bytes(64, 0x45)});
      }
      // Table 4-20 permits IF changes at CPL = IOPL. With CPL 3
      // and IOPL 0 the protected-mode form preserves IF.
      for (unsigned iopl : {0u, 3u}) {
        Bytes flags = n == 2 ? Bytes{0x68,2,2,0x9d}
                             : Bytes{0x66,0x68,2,2,0x24,0,0x66,0x9d};
        auto &t = add(std::format("popf{} set IF iopl {}", 8 * n, iopl), flags,
                      vm86 && iopl < 3 ? 13 : 3);
        t.flags = (vm86 ? VM_FLAG : 0) | (iopl << 12) | 2;
      }
      if (model_only || (leaf(1).ecx & bit_POPCNT)) {
        for (int left : {n, n - 1}) {
          Bytes count{0x36,0xf3};
          if (n == 4) count.push_back(0x66);
          count.insert(count.end(), {0x0f,0xb8,6,u8(-left),0xff});
          auto &t = add(std::format("popcnt{} left {}", 8 * n, left), count, left < n ? 12 : 3);
          t.patches.push_back({VM_STACK + 0xfffc, {0x81,0x40,0xff,0x04}});
        }
      }
    }

    for (bool addr : {false, true}) {
      for (int size : {1, 2, 4}) for (bool df : {false, true}) {
        Bytes code = {0x66,0xbe,0,4,0,0, 0x66,0xb9,2,0,0,0};
        if (addr) code.push_back(0x67);
        if (size == 4) code.push_back(0x66);
        code.insert(code.end(), {0xf3,0x36,u8(size == 1 ? 0xac : 0xad)});
        auto &t = add(std::format("rep lods{} 67={} DF={}", size * 8, addr, df), code);
        if (df) t.flags |= 0x400;
        t.patches.push_back({VM_STACK + 0x3fc, {1,2,3,4,5,6,7,8,9,10,11,12}});
      }
      for (u8 op : {0xe0, 0xe1, 0xe2}) for (bool wide : {false, true}) {
        Bytes code = {0x66,0xb9,1,0,1,0}; // ECX=10001h, CX=1
        if (addr) code.push_back(0x67);
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {op,2, 0xb0,0x55});
        add(std::format("loop {:x} 67={} 66={}", op, addr, wide), code);
      }
    }
    // Load ES from SS, then try a CS override. DI wraps at the end
    // of ES, but EDI reaches 10000h and faults on the next element.
    for (int bytes : {1, 2, 4}) for (bool scan : {false, true}) {
      auto name = std::format("{}{} ", scan ? "scas" : "stos", bytes * 8);
      for (bool addr32 : {false, true}) for (u8 prefix : {0, 0xf2, 0xf3}) {
        int pos = 0x10000 - bytes;
        Bytes code{0x16,0x07, 0x66,0xbf,u8(pos),0xff,u8(addr32 ? 0 : 0x54),0,
                   0x66,0xb8,0xef,0xcd,0xab,0x89}; // ES=SS, EDI, EAX
        if (prefix)
          code.insert(code.end(), {0x66,0xb9,2,0,u8(!addr32),0, prefix}); // ECX or CX
        if (addr32) code.push_back(0x67);
        if (bytes == 4) code.push_back(0x66);
        code.insert(code.end(), {0x2e, u8((scan ? 0xae : 0xaa) + (bytes != 1))});
        auto &t = add(name + std::format("wrap 67={} prefix={:02x}", addr32, prefix),
                      code, prefix && addr32 ? 13 : 3);
        Bytes match{0xef,0xcd,0xab,0x89};
        match.resize(bytes);
        if (prefix == 0xf2) match[0] ^= 1;
        t.patches.push_back({VM_STACK + pos, match});
      }
    }
    // An SS override cannot redirect a scan or store. A word that
    // exceeds the ES limit raises #GP, including in virtual-8086 mode.
    for (u8 op : {0xab, 0xaf}) {
      std::string name = op == 0xab ? "stosw" : "scasw";
      add(name + " beyond ES", {0x16,0x07, 0xbf,0xff,0xff, 0xb8,1,0, 0x36,op}, 13);
      add(name + " empty CX", {0x16,0x07, 0xbf,0xff,0xff, 0xb8,1,0,
                                0x66,0xb9,0,0,1,0, 0xf3,op});
      if (!vm86) {
        add(name + " null ES", {0xbf,0,4, 0xb8,1,0, op}, 13);
        add(name + " read-only ES", {0x0e,0x07, 0xbf,0,4, 0xb8,1,0, op},
            op == 0xab ? 13 : 3);
      }
    }
    // SHL/SAL, SHR, the /6 alias and SAR. Distinguish implicit
    // one, CL (masked to one) and imm8 (masked to zero) by giving
    // CL a different value for the implicit and immediate forms.
    for (int bits : {8, 16, 32}) for (int digit : {4, 5, 6, 7}) {
      for (u8 base : {0xd0, 0xd2, 0xc0}) for (bool mem : {false, true}) {
        Bytes code{0x66,0xb8,0x81,0x80,0x23,0x91, 0xb9,u8(base == 0xd2 ? 33 : 2),0};
        if (mem) code.push_back(0x36);
        if (bits == 32) code.push_back(0x66);
        u8 op = base + (bits != 8);
        code.insert(code.end(), {op, u8((digit << 3) | (mem ? 6 : 0xc0))});
        if (mem) code.insert(code.end(), {0xfc,0xff});
        if (base == 0xc0) code.push_back(32);
        auto &t = add(std::format("scalar shift {:02x} /{} {} {}", op, digit, bits,
                                  mem ? "ss:[fffc]" : "reg"), std::move(code));
        if (mem) t.patches.push_back({VM_STACK + 0xfffc, {0x81,0x80,0x23,0x91}});
        if (base != 0xc0) clear_undefined_flags(t, 0x10);
      }
    }
    // SHLD/SHRD shift in DX or EDX. A count of 16 replaces a
    // whole word and still defines CF. CL supplies a one-bit shift.
    for (u8 op : {0xa4, 0xa5, 0xac, 0xad}) for (bool wide : {false, true}) {
      for (bool mem : {false, true}) {
        Bytes code{0x66,0xb8,0x81,0x80,0x23,0x91, 0x66,0xba,0x67,0x45,0xab,0x89,
                   0xb9,33,0};
        if (mem) code.push_back(0x36);
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {0x0f, op, u8(mem ? 0x16 : 0xd0)});
        if (mem) code.insert(code.end(), {0xfc,0xff});
        if (!(op & 1)) code.push_back(16);
        auto &t = add(std::format("scalar shift 0f {:02x} {} {}", op, wide ? 32 : 16,
                                  mem ? "ss:[fffc]" : "reg"), std::move(code));
        if (mem) t.patches.push_back({VM_STACK + 0xfffc, {0x81,0x80,0x23,0x91}});
        clear_undefined_flags(t, op & 1 ? 0x10 : 0x810);
      }
    }
    // Even a zero effective count writes the destination. SS:ffff
    // cannot hold a word and protected-mode CS is read-only.
    for (int digit : {4, 5, 6, 7}) {
      u8 m = (digit << 3) | 6;
      add(std::format("scalar shift /{} past SS", digit), {0x36,0xc1,m,0xff,0xff,32}, 12);
      if (!vm86)
        add(std::format("scalar shift /{} read-only", digit), {0x2e,0xc1,m,0,4,32}, 13);
    }
    for (u8 op : {0xa4, 0xac}) {
      add(std::format("scalar shift {:02x} past SS", op), {0x36,0x0f,op,0x16,0xff,0xff,32}, 12);
      if (!vm86)
        add(std::format("scalar shift {:02x} read-only", op), {0x2e,0x0f,op,0x16,0,4,32}, 13);
    }

    // BMI2 shifts use a dword and the low five count bits in
    // protected 16-bit code for both W values. VM86 rejects VEX.
    if (model_only || (leaf(7).ebx & bit_BMI2)) {
      for (u8 pp : {1, 2, 3}) for (bool w : {false, true}) {
        for (int delta : {-1, 0, 1}) {
          Bytes code{0x66,0xb9,33,0,0xff,0xff, 0x66,0xba,0x67,0x45,0xab,0x89};
          bool mem = delta >= 0;
          if (mem) code.push_back(0x36);
          code.insert(code.end(), {0xc4,0xe2,u8((w ? 0xf0 : 0x70) | pp),0xf7,
                                   u8(mem ? 6 : 0xc2)});
          if (mem) code.insert(code.end(), {u8(0xfc + delta),0xff});
          auto &t = add(std::format("scalar shift {} W{} {}",
                                    pp == 1 ? "shlx" : pp == 2 ? "sarx" : "shrx",
                                    int(w), !mem ? "edx" : delta ? "ss:[fffd]" : "ss:[fffc]"),
                        std::move(code), vm86 ? 6 : delta == 1 ? 12 : 3);
          if (mem) t.patches.push_back({VM_STACK + 0xfffc, {0x67,0x45,0xab,0x89}});
        }
      }
    }

    // 66h permits a target beyond FFFFh. With just 67h the target
    // wraps even though the counter is ECX.
    add("loop o32 beyond CS #GP", {0xb9,2,0, 0x66,0xe2,0x10}, 13).ip = 0xfff0;
    auto &t = add("loop a32 wrap IP", {0x66,0xb9,2,0,0,0, 0x67,0xe2,0x10});
    t.ip = 0xfff0;
    t.patches.push_back({VM_CODE + 9, {0xcc}});
  }
}

// A 16-bit user CS and VM86 both run at CPL 3. The saved INT3 or
// fault frame exposes IF, VIF, VIP, AC and the arithmetic flags.
static void add_set_tests(std::vector<Test> &ts, bool model_only) {
  for (bool vm86 : {false, true}) {
    auto add = [&](std::string name, Bytes code, unsigned vector = 3) -> Test & {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      ts.push_back(std::move(t));
      return ts.back();
    };
    add("stc", {0xf9});
    add("std", {0xfd});
    if (!vm86) add("stac at CPL 3", {0x0f,0x01,0xcb}, 6);
    for (u8 op : {0xf9, 0xfb, 0xfd})
      add(std::format("lock {:02x}", op), {0xf0,op}, 6).flags &= ~0x3000;
    // Table 4-22. At IOPL < 3 only the matching virtual interrupt
    // control (PVI or VME) permits STI, and only with VIP clear.
    for (unsigned iopl = 0; iopl < 4; iopl++) for (bool vip : {false, true})
    for (unsigned cr4 : {1, 2}) {
      bool virt = cr4 == (vm86 ? 1 : 2);
      auto name = std::format("sti IOPL={} VIP={} CR4={}", iopl, vip, cr4);
      auto &t = add(name, {0xfb}, iopl == 3 || (virt && !vip) ? 3 : 13);
      t.flags = (vm86 ? VM_FLAG : 0) | 2 | (iopl << 12) | (vip ? VIP_FLAG : 0);
      t.cr4 = cr4;
    }

    if (!model_only && !(leaf(1).ecx & bit_XSAVE)) continue;
    for (bool vex : {false, true}) {
      if (vex && !model_only && !(leaf(1).ecx & bit_AVX)) continue;
      for (u8 offset : {0xfc, 0xfd}) {
        Bytes code = {0x36}; // SS:[fffc] or SS:[fffd]
        if (vex) code.insert(code.end(), {0xc5,0xf8});
        else code.push_back(0x0f);
        code.insert(code.end(), {0xae,0x1e,offset,0xff});
        auto name = std::format("{}stmxcsr at ff{:02x}", vex ? "v" : "", offset);
        auto &t = add(name, std::move(code), vm86 && vex ? 6 : offset == 0xfc ? 3 : 12);
        t.cr4 = 0x40600;
        t.xcr0 = vex ? 7 : 3;
        t.patches.push_back({VM_STACK + 0xfffb, Bytes(8, 0xcc)});
      }
    }
  }
}

// With CS.D=0 check all three count encodings, both sides of the
// five-bit count wrap, and both incoming values of CF (the two fills).
static void add_rotate_tests(std::vector<Test> &ts, bool model_only) {
  constexpr const char *ops[] = {"rol", "ror", "rcl", "rcr"};
  for (bool vm86 : {false, true}) {
    auto add = [&](std::string name, Bytes code, unsigned vector = 3) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      t.patches.push_back({VM_STACK + 0xfffc, {0x81,0x7f,0x66,0x95}});
      ts.push_back(std::move(t));
    };
    for (u8 digit = 0; digit < 4; digit++) {
      u8 disp = (digit << 3) | 6;
      for (int bits : {8, 16, 32}) for (bool mem : {false, true})
      for (u8 op : {0xd0, 0xd2, 0xc0}) for (u8 count : {32, 33}) {
        if (op == 0xd0 && count == 32) continue;
        Bytes code = {0x66,0xb8,0xf3,0x98,0xcc,0x52, 0xb1,u8(op == 0xd2 ? count : count ^ 1)};
        if (mem) code.push_back(0x36); // SS
        if (bits == 32) code.push_back(0x66);
        code.push_back(op + (bits != 8));
        code.push_back(mem ? disp : 0xc0 | (digit << 3));
        if (mem) code.insert(code.end(), {0xfc,0xff});
        if (op == 0xc0) code.push_back(count);
        add(std::format("{} {} {} op={:x} count={}", ops[digit], bits,
                        mem ? "mem" : "reg", op, op == 0xd0 ? 1 : count), std::move(code));
      }
      // A masked zero still requires a writable destination.
      std::string name = ops[digit];
      add(name + " crosses SS", {0x36,0xc1,disp,0xff,0xff,32}, 12);
      add(name + " LOCK before SS", {0xf0,0x36,0xd1,disp,0xff,0xff}, 6);
      if (!vm86) add(name + " read-only CS", {0x2e,0xc1,disp,0,4,32}, 13);
    }

    if (model_only || (leaf(7).ebx & bit_BMI2)) for (u8 p : {0x7b, 0xfb}) {
      std::string name = std::format("rorx W{}", p >> 7);
      // VEX.W is ignored outside 64-bit mode. Protected mode reads
      // exactly four bytes even with CS.D=0. VM86 rejects VEX.
      add(name + " reg", {0x66,0xb9,1,2,3,4, 0xc4,0xe3,p,0xf0,0xc1,33}, vm86 ? 6 : 3);
      add(name + " at SS limit", {0x36,0xc4,0xe3,p,0xf0,6,0xfc,0xff,31}, vm86 ? 6 : 3);
      add(name + " crosses SS", {0x36,0xc4,0xe3,p,0xf0,6,0xfd,0xff,32}, vm86 ? 6 : 12);
    }
  }
}

// Exercise all bit-test forms with CS.D clear. The register index -1
// wraps a base of zero to the last whole unit of SS. F8h as an immediate
// stays in the first unit, selecting bit 8 or 24.
static void add_bit_string_tests(std::vector<Test> &ts) {
  struct Op { const char *name; u8 opcode; u8 digit; };
  constexpr Op ops[] = {{"bt", 0xa3, 4}, {"btc", 0xbb, 7}, {"btr", 0xb3, 6}, {"bts", 0xab, 5}};
  for (bool vm86 : {true, false}) for (auto op : ops)
  for (bool wide : {false, true}) for (bool imm : {false, true}) {
    Test t{std::string(vm86 ? "vm86 " : "protected16 ") + op.name +
           (wide ? " dword" : " word") + (imm ? " imm8" : " index"),
           {0x66,0xb8,0x12,0x5a,0x04,0x52, 0xbd,0,0}}; // mov eax,52045a12h; mov bp,0
    if (!vm86) {
      t.flags &= ~VM_FLAG;
      t.vm86_frame = false;
    }
    if (!imm) t.code.insert(t.code.end(), {0x66,0xb9,0xff,0xff,0xff,0xff}); // mov ecx,-1
    for (bool mem : {false, true}) {
      if (wide) t.code.push_back(0x66);
      u8 rm = mem ? 0x46 : 0xc0; // [bp+disp8] or (E)AX
      t.code.insert(t.code.end(), {0x0f, u8(imm ? 0xba : op.opcode),
                                   u8(rm | ((imm ? op.digit : 1) << 3))});
      if (mem) t.code.push_back(0);
      if (imm) t.code.push_back(0xf8);
      // Save the defined register-form flags before testing memory.
      if (!mem) t.code.insert(t.code.end(), {0x0f,0x92,0xc2, 0x0f,0x94,0xc6}); // setc dl; setz dh
    }
    t.patches.push_back({VM_STACK, {0,1,0,1}});
    t.patches.push_back({VM_STACK + 0xffff, {0x80}});
    clear_undefined_flags(t, 0x894); // OF, SF, AF and PF
    ts.push_back(std::move(t));
  }
}

// Exercise the operand-size and stack-address attributes independently.
// CS.D=0, SS.B=0 preserves the high half of ESP. A 67 prefix must not
// change the width of the implicit accesses through SS.
static void add_enter_tests(std::vector<Test> &ts) {
  for (bool vm86 : {false, true})
  for (bool stack32 : {false, true})
  for (bool op32 : {false, true}) {
    if (vm86 && stack32) continue;
    std::string tag = (vm86 ? "vm86 ENTER " : "protected16 ENTER ") +
                      std::to_string(op32 ? 32 : 16) + " stack" +
                      std::to_string(stack32 ? 32 : 16);
    auto add = [&](std::string name, u32 bp, u16 sp, u16 alloc, u8 level, u8 vector) {
      Test t{tag + name, {0x66, 0xbd, u8(bp), u8(bp >> 8), u8(bp >> 16), u8(bp >> 24)}};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.user_stack32 = stack32;
      t.sp = stack32 ? sp : (0x12340000 | sp);
      t.vector = vector;
      t.code.push_back(0x67);
      if (op32) t.code.push_back(0x66);
      t.code.insert(t.code.end(), {0xc8, u8(alloc), u8(alloc >> 8), level});
      t.patches.push_back({VM_STACK + 0x2f8, {1,2,3,4,5,6,7,8}});
      ts.push_back(std::move(t));
    };
    add(" nested", stack32 ? 0x300 : 0x98760300, 0xff01, 5, 0x23, 3);
    add(" first push crosses SS limit", 0, 1, 0, 0, 12);
    add(" frame read crosses SS limit", 1, 0xff00, 0, 2, 12);
    add(" allocation below zero", 0x12345678, 8, 16, 0, stack32 ? 12 : 3);
    add(" final check crosses SS limit", 0x12345678, 8, op32 ? 5 : 7, 0, 12);
  }
}

static void add_arithmetic_tests(std::vector<Test> &ts, bool model_only) {
  // Both entries use a 16-bit code segment. The two background fills
  // exercise both values of the input AF, CF and OF in the IRETD frame.
  for (bool vm86 : {true, false}) {
    auto add = [&](const std::string &name, Bytes code, u16 undefined = 0) {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      if (undefined) clear_undefined_flags(t, undefined);
      ts.push_back(std::move(t));
    };
    // Protected16 and VM86 are both CPL 3. LOCK raises #UD before
    // the privilege check, including on the F3 encoding.
    for (bool noinv : {false, true}) for (bool lock : {false, true}) {
      Bytes code{0x0f, 9};
      if (noinv) code.insert(code.begin(), 0xf3);
      if (lock) code.insert(code.begin(), 0xf0);
      add(std::format("wait and writeback {}{} CPL3", lock ? "lock " : "",
                      noinv ? "wbnoinvd" : "wbinvd"), code);
      ts.back().vector = lock ? 6 : 13;
    }
    // Both entries run at CPL 3. Setting CR4.FSGSBASE does not make
    // any of the four register operations legal with CS.L clear.
    if (model_only || (leaf(7).ebx & bit_FSGSBASE)) {
      for (u8 op = 0; op < 4; op++) {
        add("fsgsbase /" + std::to_string(op), {0xf3,0x0f,0xae,u8(0xc0 | (op << 3))});
        ts.back().cr4 = 1U << 16;
        ts.back().vector = 6;
      }
    }
    if (model_only || (leaf(0x80000001).edx & (1U << 27))) {
      add("rdtscp with CR4.TSD", {0x0f,0x01,0xf9});
      ts.back().cr4 = 4;
      ts.back().vector = 13;
      add("lock rdtscp with CR4.TSD", {0xf0,0x0f,0x01,0xf9});
      ts.back().cr4 = 4;
      ts.back().vector = 6;
    }

    add("rdmsr at CPL 3", {0x66,0xb9,0x10,0,0,0, 0x0f,0x32});
    ts.back().vector = 13;
    add("rdmsrlist unavailable", {0xf2,0x0f,1,0xc6});
    ts.back().vector = 6;
    add("wrmsr at CPL 3", {0x66,0xb9,0x81,0,0,0xc0, 0x0f,0x30});
    ts.back().vector = 13;
    add("lock wrmsr at CPL 3", {0xf0,0x0f,0x30});
    ts.back().vector = 6;
    add("wrmsrlist outside 64-bit mode", {0xf3,0x0f,1,0xc6});
    ts.back().vector = 6;
    if (model_only || !(leaf(7, 1).eax & (1u << 19))) {
      add("wrmsrns unavailable", {0x0f,1,0xc6});
      ts.back().vector = 6;
    }
    add("wrmsrns immediate outside 64-bit mode", {0xc4,0xe7,0x7a,0xf6,0xc3,0x81,0,0,0xc0});
    ts.back().vector = 6;
    // The unavailable MAP7 encoding can cross CS.limit before #UD,
    // including in VM86 and with an invalid legacy prefix.
    if (model_only || !(leaf(7, 1).ecx & (1u << 5))) {
      for (bool lock : {false, true}) for (unsigned n : {2, 4, 5, 6}) {
        Bytes op{0xc4,0xe7,0x7a,0xf6,0xc3,0xff};
        op.resize(n);
        if (lock) op.insert(op.begin(), 0xf0);
        add(std::format("wrmsrns immediate LOCK={} last {} bytes", lock, n), op);
        ts.back().ip = 0x10000 - op.size();
        ts.back().vector = n < (__builtin_cpu_is("amd") ? 5 : 6) ? 13 : 6;
      }
    }
    add("wrpkru disabled invalid inputs", {0x66,0xb9,1,0,0,0, 0x66,0xba,1,0,0,0, 0x0f,1,0xef});
    ts.back().vector = 6;
    add("rdpkru disabled", {0x66,0x31,0xc9, 0x0f,1,0xee});
    ts.back().vector = 6;
    add("wrpkru disabled", {0x66,0x31,0xc9, 0x66,0x31,0xd2, 0x0f,1,0xef});
    ts.back().vector = 6;
    add("rdpmc with PCE clear", {0x66,0x31,0xc9, 0x0f,0x33});
    ts.back().vector = 13;
    add("rdtsc with TSD", {0x0f,0x31});
    ts.back().cr4 = 4;
    ts.back().vector = 13;
    add("rdsspd disabled", {0xf3,0x0f,0x1e,0xc8});
    if (model_only || (leaf(7).ecx & bit_RDPID)) {
      // RDPID ignores CS.D, 66h and CR4.TSD. TSC_AUX defaults to zero.
      for (bool prefix : {false, true}) {
        Bytes code{0x66,0xbb,0xef,0xcd,0xab,0x89};
        if (prefix) code.push_back(0x66);
        code.insert(code.end(), {0xf3,0x0f,0xc7,0xfb});
        add(prefix ? "rdpid 66 TSD" : "rdpid TSD", code);
        ts.back().cr4 = 4;
      }
    }
    for (bool seed : {false, true}) {
      if (!model_only && !(seed ? leaf(7).ebx & bit_RDSEED : leaf(1).ecx & bit_RDRND)) continue;
      for (bool dword : {false, true}) {
        Bytes code{0x66,0xbb,1,2,3,4, 0x66,0xb9,0,0,0,0};
        if (dword) code.push_back(0x66);
        code.insert(code.end(), {0x0f,0xc7,u8(seed ? 0xfb : 0xf3)});
        if (dword) code.push_back(0x66);
        code.insert(code.end(), {0x0f,0x42,0xd9, 0xf8}); // CMOVC BX,CX or EBX,ECX then CLC
        add(std::string(seed ? "rdseed" : "rdrand") + (dword ? "32" : "16"), code);
      }
    }

    // CPUID writes four dwords even with CS.D=0. The AVX state
    // component has the same layout on both guests.
    if (model_only || (leaf(1).ecx & bit_AVX))
      add("cpuid 0dh.2", {0x66,0xb8,0x0d,0,0,0, 0x66,0xb9,2,0,0,0, 0x0f,0xa2});
    add("lock cpuid", {0xf0,0x0f,0xa2});
    ts.back().vector = 6;

    if (model_only || (leaf(1).ecx & bit_SSE4_2)) {
      // F1 selects a word by default even though CRC32 always
      // writes a dword. No SIMD state needs to be enabled.
      for (int width : {8, 16, 32}) for (bool memory : {false, true}) {
        Bytes code{0x66,0xb8,0xef,0xbe,0xad,0xde}; // mov eax,deadbeefh
        if (memory) code.push_back(0x36); // SS:
        else code.insert(code.end(), {0x66,0xb9,0x80,0x98,0x32,0x56});
        if (width == 32) code.push_back(0x66);
        code.insert(code.end(), {0xf2,0x0f,0x38,u8(width == 8 ? 0xf0 : 0xf1),
                                  u8(memory ? 0x06 : 0xc1)});
        if (memory) code.insert(code.end(), {0,1});
        add("crc32 " + std::to_string(width) + (memory ? " ss:[100h]" : " reg"),
            std::move(code));
        if (memory) ts.back().patches.push_back({VM_STACK + 0x100, {0x80,0x98,0x32,0x56}});
      }
      add("crc32 eax,word ss:[ffffh]", {0x36,0xf2,0x0f,0x38,0xf1,6,0xff,0xff});
      ts.back().vector = 12;
      add("lock crc32 eax,cx", {0xf0,0xf2,0x0f,0x38,0xf1,0xc1});
      ts.back().vector = 6;
    }

    // MWAIT is unavailable even with all hint and extension bits clear.
    add("mwait", {0x66,0x31,0xc0, 0x66,0x31,0xc9, 0x0f,1,0xc9});
    ts.back().vector = 6;
    add("nop ss:[ffffh]", {0x36,0x0f,0x1f,6,0xff,0xff});
    add("nop ss:[10000h]", {0x36,0x67,0x66,0x0f,0x1f,5,0,0,1,0});
    add("neg ax signed minimum", {0xb8,0,0x80, 0xf7,0xd8});
    add("not eax", {0x66,0xb8,1,2,3,4, 0x66,0xf7,0xd0});
    add("or ax,-128", {0xb8,1,0, 0x83,0xc8,0x80}, 0x10);
    for (u8 op : {0x16, 0x1e}) {
      add(op == 0x16 ? "not ss:[ffffh]" : "neg ss:[ffffh]", {0x36,0xf7,op,0xff,0xff});
      ts.back().vector = 12;
    }
    add("or ss:[ffffh],0", {0x36,0x83,0x0e,0xff,0xff,0});
    ts.back().vector = 12;

    // AX adjustments can carry or borrow across bit 7. Only CF and AF
    // are defined for AAA/AAS and only SF, ZF and PF for AAD/AAM.
    add("aaa", {0xb8,0xfa,0x4a, 0x37}, 0x8c4);
    add("aas", {0xb8,0x03,0x4a, 0x3f}, 0x8c4);
    add("aad 16", {0xb8,0x04,0x0a, 0xd5,0x10}, 0x811);
    add("aam 16", {0xb8,0xa4,0xff, 0xd4,0x10}, 0x811);
    add("aam 0 #DE", {0xb8,0xa4,0xff, 0xd4,0x00});
    ts.back().vector = 0;

    add("adc ax,0", {0xb8,0xff,0xff, 0x15,0,0});
    add("add eax,1", {0x66,0xb8,0xff,0xff,0xff,0x7f, 0x66,0x83,0xc0,1});
    add("and ax,8000h", {0xb8,0x5a,0xa5, 0x25,0,0x80}, 0x10);
    // ANDN uses 32-bit operands even with CS.D=0 and VEX.W=1. BMI1
    // needs no AVX state. VM86 rejects the prefix (SDM Vol. 2A p. 3-62,
    // APM Vol. 3 pp. 95-96). Only a completed ANDN leaves PF/AF undefined.
    if (model_only || (leaf(7).ebx & bit_BMI)) {
      for (bool memory : {false, true}) for (bool w : {false, true}) {
        Bytes code = {0x66,0xb9,0x78,0x56,0x34,0x12}; // mov ecx,12345678h
        if (memory)
          code.insert(code.end(), {0xbf,0,4, 0x36}); // mov di,400h; SS:
        else
          code.insert(code.end(), {0x66,0xba,0xef,0xcd,0xab,0x89}); // mov edx,89abcdefh
        code.insert(code.end(), {0xc4,0xe2,u8(w ? 0xf0 : 0x70),0xf2,u8(memory ? 5 : 0xc2)});
        std::string name = std::string("andn eax,ecx,") + (memory ? "ss:[di]" : "edx") +
                           (w ? " W1" : " W0");
        add(name, std::move(code), vm86 ? 0 : 0x14);
        if (vm86) ts.back().vector = 6;
        if (memory) ts.back().patches.push_back({VM_STACK + 0x400, {0xef,0xcd,0xab,0x89}});
      }
    }

    add("pconfig unavailable", {0x66,0xb8,0xff,0xff,0xff,0xff, 0x0f,0x01,0xc5});
    ts.back().vector = 6;
    // PDEP and PEXT use a 32-bit mask at the end of SS even with
    // CS.D=0 and W=1. VM86 rejects VEX before the limit check.
    if (model_only || (leaf(7).ebx & bit_BMI2)) {
      for (bool w : {false, true}) for (u8 pp : {2, 3}) {
        for (int delta : {0, 1}) {
          add(std::format("{} W{} ss:[ff{}]", pp == 2 ? "pext" : "pdep",
                          int(w), delta ? "fd" : "fc"),
              {0x66,0xb9,0xef,0xcd,0xab,0x89, 0x36,0xc4,0xe2,u8((w ? 0xf0 : 0x70) | pp),
               0xf5,0x06,u8(0xfc + delta),0xff});
          ts.back().patches.push_back({VM_STACK + 0xfffc, {0xa1,0,0,0x83}});
          if (vm86 || delta) ts.back().vector = vm86 ? 6 : 12;
        }
      }
    }

    // Only ZF is defined by both manuals on a successful bit scan.
    // A word read at FFFEh fits in SS. A dword must fault before
    // changing any flags or destination bits.
    for (u8 op : {0xBC, 0xBD}) {
      add(op == 0xBC ? "bsf ax,cx zero" : "bsr ax,cx zero",
          {0xb9,0,0, 0x0f,op,0xc1}, ARITH & ~0x40);
      add(op == 0xBC ? "bsf eax,ecx" : "bsr eax,ecx",
          {0x66,0xb9,0,0,0x04,0x40, 0x66,0x0f,op,0xc1}, ARITH & ~0x40);
      add(op == 0xBC ? "bsf ax,ss:[fffe]" : "bsr ax,ss:[fffe]",
          {0x36,0x0f,op,0x06,0xfe,0xff}, ARITH & ~0x40);
      ts.back().patches.push_back({VM_STACK + 0xfffe, {0x04,0x40}});
      add(op == 0xBC ? "bsf eax,ss:[fffe] #SS" : "bsr eax,ss:[fffe] #SS",
          {0x66,0x36,0x0f,op,0x06,0xfe,0xff});
      ts.back().vector = 12;
    }
    add("bswap eax", {0x66,0xb8,0x78,0x56,0x34,0x12, 0x66,0x0f,0xc8});
    // Clear the undefined low word and compare the rest, including flags.
    add("bswap ax", {0x66,0xb8,0x78,0x56,0x34,0x12, 0x0f,0xc8, 0xb8,0,0});

    // Mandatory 66 and F3 both select a 32-bit operation even with CS.D=0.
    for (u8 prefix : {0x66, 0xf3})
      add(prefix == 0x66 ? "adcx eax,ecx" : "adox eax,ecx",
          {0x66,0xb8,0xff,0xff,0xff,0xff, 0x66,0xb9,0,0,0,0,
           prefix,0x0f,0x38,0xf6,0xc1});

    // CS.D = 0 reverses the 98h defaults. Leave the top of EAX
    // at the background fill to check that CBW preserves it.
    add("cbw", {0xb8,0x80,0x12, 0x98});
    add("cwde", {0xb8,0x7f,0x80, 0x66,0x98});
    add("clc", {0xf8});
    add("cmc", {0xf5});
    add("std; cld", {0xfd,0xfc});
    // FLD1 leaves TOP=7. FNSTSW makes the effect of EMMS visible in AX.
    add("fld1; emms; fnstsw ax", {0xd9,0xe8, 0x0f,0x77, 0xdf,0xe0});
    ts.back().x87 = true;
    add("endbr32", {0xf3,0x0f,0x1e,0xfb});
    add("endbr64", {0xf3,0x0f,0x1e,0xfa});
    // At 0100h, JMP AX skips HLT and lands on the marker at 0106h.
    // Both forms behave as NOPs with IBT off, including at CPL 3.
    for (u8 last : {0xfb, 0xfa}) {
      std::string tag = last == 0xfb ? "endbr32" : "endbr64";
      add("jmp ax to " + tag, {0xb8,6,1, 0xff,0xe0, 0xf4, 0xf3,0x0f,0x1e,last});
      add("lock " + tag, {0xf0,0xf3,0x0f,0x1e,last});
      ts.back().vector = 6;
    }
    add("encodekey128 without KL", {0xf3,0x0f,0x38,0xfa,0xc1});
    ts.back().vector = 6;
    add("encodekey256 without KL", {0xf3,0x0f,0x38,0xfb,0xc1});
    ts.back().vector = 6;
    // KVM need not advertise ENQCMD even on CPUs that execute it.
    // Match kvm-harness.cpp and use the host bit. Without a valid
    // PASID or CPL 0 respectively, the supported opcodes take #GP.
    u32 eax, ebx, ecx, edx;
    bool supported = model_only || (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) &&
                                    (ecx & bit_ENQCMD));
    for (u8 prefix : {0xf2, 0xf3}) {
      add(prefix == 0xf2 ? "enqcmd ax,ss:[di]" : "enqcmds ax,ss:[di]",
          {0xbf,0,4, 0x36,prefix,0x0f,0x38,0xf8,0x05});
      ts.back().has_enqcmd = supported;
      ts.back().vector = supported ? 13 : 6;
      add(prefix == 0xf2 ? "enqcmd eax,ss:[edi]" : "enqcmds eax,ss:[edi]",
          {0x66,0xbf,0,4,0,0, 0x36,0x67,prefix,0x0f,0x38,0xf8,0x07});
      ts.back().has_enqcmd = supported;
      ts.back().vector = supported ? 13 : 6;
      // A 64-byte load at FFC1h would raise #SS. The invalid PASID
      // or CPL check precedes it and LOCK has priority over both.
      std::string name = prefix == 0xf2 ? "enqcmd" : "enqcmds";
      add(name + " source beyond SS", {0x36,prefix,0x0f,0x38,0xf8,0x06,0xc1,0xff});
      ts.back().has_enqcmd = supported;
      ts.back().vector = supported ? 13 : 6;
      add("lock " + name, {0xf0,0x36,prefix,0x0f,0x38,0xf8,0x06,0xc1,0xff});
      ts.back().has_enqcmd = supported;
      ts.back().vector = 6;
    }
    // Compare 16- and 32-bit register writes with a memory destination
    // ending exactly at the SS limit. VM86 rejects all of group 6.
    for (int op : {0, 1, 4}) {
      std::string name = std::string("system store ") + (op == 0 ? "sldt" : op == 1 ? "str" : "smsw");
      for (bool wide : {false, true}) {
        auto store = [&](std::string suffix, int offset, bool umip = false) {
          Bytes code;
          if (offset >= 0) code.push_back(0x36);
          if (wide) code.push_back(0x66);
          code.insert(code.end(), {0x0f, u8(op == 4), u8(op * 8 + (offset >= 0 ? 6 : 0xc0))});
          if (offset >= 0) code.insert(code.end(), {u8(offset), u8(offset >> 8)});
          add(name + (wide ? "32 " : "16 ") + suffix, code);
          if (umip) ts.back().cr4 |= 1u << 11;
          // SMSW EAX outside 64-bit mode, SDM Vol. 2B p. 4-659.
          if (op == 4 && wide && offset < 0 && !umip && !__builtin_cpu_is("amd"))
            ts.back().undefined_eax = 0xffff0000U;
          ts.back().vector = vm86 && op != 4 ? 6 : umip ? 13 : offset == 0xffff ? 12 : 3;
        };
        store("reg", -1);
        store("ss:fffe", 0xfffe);
        store("ss:ffff", 0xffff);
        if (model_only || (leaf(7).ecx & (1u << 2))) {
          store("UMIP reg", -1, true);
          store("UMIP ss:ffff", 0xffff, true);
        }
      }
    }
    add("system store stui", {0xf3,0x0f,1,0xef});
    ts.back().vector = 6;
    add("system store sttilecfg", {0xc4,0xe2,0x79,0x49,0x06,0,1});
    ts.back().vector = 6;
    // PTWRITE executes natively even when KVM omits the CPUID bit.
    // No 66h is needed for a dword read in 16-bit code.
    bool ptwrite = model_only || (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) &&
                   (ebx & (1U << 25)) && __get_cpuid_count(0x14, 0, &eax, &ebx, &ecx, &edx) &&
                   (ebx & (1U << 4)));
    add("ptwrite eax", {0xf3,0x0f,0xae,0xe0});
    ts.back().has_ptwrite = ptwrite;
    ts.back().vector = ptwrite ? 3 : 6;
    for (u8 low : {0xfc, 0xfd}) {
      add("ptwrite ss:" + std::to_string(0xff00 + low), {0x36,0xf3,0x0f,0xae,0x26,low,0xff});
      ts.back().has_ptwrite = ptwrite;
      ts.back().vector = !ptwrite ? 6 : low == 0xfc ? 3 : 12;
    }
    // PTWRITE checks segment access before #AC, then translates the
    // dword. Keep the second page absent with either value of AM.
    auto pt_mem = [&](const char *name, u8 seg, u16 off, unsigned vector) -> Test & {
      add(std::string("ptwrite ") + name, {seg,0xf3,0x0f,0xae,0x26,u8(off),u8(off >> 8)});
      auto &t = ts.back();
      t.has_ptwrite = ptwrite;
      t.flags |= 1u << 18;
      t.alignment_mask = true;
      t.vector = ptwrite ? vector : 6;
      return t;
    };
    pt_mem("unaligned CS limit", 0x2e, 0xfffd, 13);
    pt_mem("unaligned SS limit", 0x36, 0xfffd, 12);
    for (bool am : {false, true}) {
      auto &t = pt_mem(am ? "split AM" : "split", 0x36, 0xffd, am ? 17 : 14);
      t.alignment_mask = am;
      t.error = t.vector == 14 ? 4 : 0;
      t.patches.push_back({PT + (VM_STACK / 4096 + 1) * 4, Bytes(4)});
    }
    if (!vm86) {
      // With SS.base misaligned, the aligned displacement faults and
      // the displacement ending in 3 yields an aligned linear address.
      for (u16 off : {0x100, 0x103}) {
        auto &t = pt_mem(off == 0x100 ? "unaligned SS base" : "aligned sum",
                         0x36, off, off == 0x100 ? 17 : 3);
        Bytes entry(8);
        store<u64>(entry, 0, descriptor(VM_STACK + 1, 0xffff, 0xf3, 0));
        t.patches.push_back({GDT + 40, std::move(entry)});
      }
    }
    add("66 ptwrite eax", {0x66,0xf3,0x0f,0xae,0xe0});
    ts.back().has_ptwrite = ptwrite;
    ts.back().vector = 6;
    // With ES = 3001h the base contributes 10h to the low six bits.
    // The store to ES:0200h is misaligned and ES:0230h is aligned.
    if (vm86 && (model_only || (leaf(7).ecx & (1u << 28)))) {
      Bytes data(64);
      for (unsigned i = 0; i < data.size(); i++) data[i] = i + 1;
      for (u8 low : {0, 0x30}) {
        add(low ? "movdir64b aligned linear address" : "movdir64b aligned offset",
            {0xb8,1,0x30, 0x8e,0xc0, 0xb8,low,2, 0x36,0x66,0x0f,0x38,0xf8,6,1,1});
        ts.back().patches.push_back({VM_STACK + 0x101, data});
        ts.back().vector = low ? 3 : 13;
      }
    }
    // The byte at SS:ffffh is valid in both modes, even at CPL 3.
    add("cldemote ss:[ffffh]", {0x36,0x0f,0x1c,0x06,0xff,0xff});
    add("clflush ss:[ffffh]", {0x36,0x0f,0xae,0x3e,0xff,0xff});
    if (model_only || (leaf(7).ebx & bit_CLFLUSHOPT))
      add("clflushopt ss:[ffffh]", {0x36,0x66,0x0f,0xae,0x3e,0xff,0xff});
    if (model_only || (leaf(7).ebx & bit_CLWB))
      add("clwb ss:[ffffh]", {0x36,0x66,0x0f,0xae,0x36,0xff,0xff});
    if (!vm86) {
      add("clac at CPL 3", {0x0f,0x01,0xca});
      ts.back().vector = 6;
      add("clts at CPL 3", {0x0f,0x06});
      ts.back().vector = 13;
      // At IOPL=0, PVI lets CLI clear VIF while preserving IF.
      add("cli with PVI", {0xfa});
      ts.back().flags = VIF_FLAG | 0x202;
      ts.back().cr4 = 2;
    }
  }
}

// A 16-bit effective address wraps between BOUND's two memory reads.
// Keep the lower bound at the end of SS and the upper bound at SS:0.
// A single operand crossing the limit must still fault.
static void add_bound_tests(std::vector<Test> &ts) {
  for (bool vm : {false, true}) {
    for (bool wide : {false, true}) {
      std::string label = std::string(vm ? "vm86 " : "protected16 ") + (wide ? "66 " : "");
      auto add = [&](std::string name, Bytes code, unsigned vector) -> Test & {
        Test t{label + name, std::move(code)};
        if (!vm) {
          t.flags &= ~VM_FLAG;
          t.vm86_frame = false;
        }
        t.vector = vector;
        ts.push_back(std::move(t));
        return ts.back();
      };
      int bytes = wide ? 4 : 2;
      for (int index : {-4, -3, 2, 3}) {
        Bytes code = {0x66, 0xb8, u8(index), u8(index >> 8), u8(index >> 16), u8(index >> 24)};
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {0x36, 0x62, 0x06, u8(-bytes), 0xff});
        Test &t = add("bound ss wrap " + std::to_string(index), std::move(code),
                      index < -3 || index > 2 ? 5 : 3);
        t.patches.push_back({VM_STACK + 65536 - bytes,
                             wide ? Bytes{0xfd,0xff,0xff,0xff} : Bytes{0xfd,0xff}});
        t.patches.push_back({VM_STACK, {2,0,0,0}});
      }
      // With 67h the upper address is 10000h. A valid lower bound
      // ensures the upper access is required on both vendors.
      Bytes flat = {0x66, 0xb8, 2, 0, 0, 0};
      if (wide) flat.push_back(0x66);
      flat.insert(flat.end(), {0x67, 0x36, 0x62, 0x05, u8(-bytes), 0xff, 0, 0});
      add("bound upper exceeds ss limit", std::move(flat), 12);
      Bytes cross = {0x66, 0xb8, 0, 0, 0, 0};
      if (wide) cross.push_back(0x66);
      cross.insert(cross.end(), {0x36, 0x62, 0x06, 0xff, 0xff});
      add("bound lower crosses ss limit", std::move(cross), 12);

      Bytes arpl = {0xb9, 3, 0};
      if (wide) arpl.push_back(0x66);
      arpl.insert(arpl.end(), {0x36, 0x63, 0x0e, 0, 2});
      Test &t = add("arpl ss:[0200],cx", std::move(arpl), vm ? 6 : 3);
      t.patches.push_back({VM_STACK + 0x200, {0x10,0x12,0x34,0x56}});
    }
  }
}

// The selector of m16:16 and m16:32 can wrap independently of the
// offset, like the upper limit of BOUND. 67h gives the same address
// for the offset but puts the selector beyond the 64 KiB SS limit.
static void add_far_pointer_wrap_tests(std::vector<Test> &ts) {
  struct Form {
    const char *name;
    Bytes opcode;
    u8 group;
  };
  const Form forms[] = {
    {"les", {0xc4}, 0}, {"lds", {0xc5}, 0}, {"lss", {0x0f,0xb2}, 0},
    {"lfs", {0x0f,0xb4}, 0}, {"lgs", {0x0f,0xb5}, 0},
    {"call", {0xff}, 3}, {"jmp", {0xff}, 5},
  };
  for (bool vm : {true, false}) {
    for (bool wide : {false, true}) {
      for (bool addr32 : {false, true}) {
        for (const Form &f : forms) {
          int bytes = wide ? 4 : 2;
          Bytes code = {0x36};  // SS override
          if (wide) code.push_back(0x66);
          if (addr32) code.push_back(0x67);
          code.insert(code.end(), f.opcode.begin(), f.opcode.end());
          code.insert(code.end(), {u8((f.group << 3) | (addr32 ? 5 : 6)), u8(-bytes), 0xff});
          if (addr32) code.insert(code.end(), {0,0});
          Test t{std::string(vm ? "vm86 " : "protected16 ") + (wide ? "32 " : "16 ") +
                 (addr32 ? "A32 " : "A16 ") + f.name + " pointer", std::move(code)};
          if (!vm) {
            t.flags &= ~VM_FLAG;
            t.vm86_frame = false;
          }
          t.vector = addr32 ? 12 : 3;
          // CALL/JMP target INT3 at CS:0400. LxS reloads the SS selector
          // into the specified segment register and falls through to INT3.
          u16 selector = f.group ? (vm ? VM_CODE >> 4 : 0x23) : (vm ? VM_STACK >> 4 : 0x2b);
          t.patches.push_back({VM_STACK + 65536 - bytes, wide ? Bytes{0,4,0,0} : Bytes{0,4}});
          t.patches.push_back({VM_STACK, {u8(selector), u8(selector >> 8)}});
          t.patches.push_back({VM_CODE + 0x400, {0xcc}});
          ts.push_back(std::move(t));
        }
      }
    }
  }
}

static void add_extension_tests(std::vector<Test> &ts, bool model_only) {
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vector = 3) -> Test & {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      ts.push_back(std::move(t));
      return ts.back();
    };
    // SS supplies the source. Set ES explicitly and test both pointer
    // widths at the last complete element in a 64 KiB segment.
    for (bool a32 : {false, true}) {
      for (int n : {1, 2, 4}) {
        auto move = [&](std::string name, u16 si, u16 di, unsigned vector) {
          Bytes code = {0x16,0x07, // push ss; pop es
                        0x66,0xbe,u8(si),u8(si >> 8),u8(a32 ? 0 : 0x12),0,
                        0x66,0xbf,u8(di),u8(di >> 8),u8(a32 ? 0 : 0x34),0,
                        0x36};
          if (a32) code.push_back(0x67);
          if (n == 4) code.push_back(0x66);
          code.push_back(n == 1 ? 0xa4 : 0xa5);
          name += " movs" + std::to_string(8 * n) + (a32 ? " a32" : " a16");
          auto &t = add(name, std::move(code), vector);
          t.patches.push_back({VM_STACK + si, {0x12,0x80,0x34,0xfe}});
        };
        move("end of SS", -n, 0x400, 3);
        move("end of ES", 0x400, -n, 3);
        if (n != 1) {
          move("past SS", 1 - n, 0x400, 12);
          move("past ES", 0x400, 1 - n, 13);
        }
      }
    }

    for (bool sign : {false, true}) for (bool word : {false, true}) {
      for (bool wide : {false, true}) {
        Bytes code = {0xbf,u8(word ? 0xfe : 0xff),0xff, 0x36};
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {0x0f, u8((sign ? 0xbe : 0xb6) | word), 0x05});
        std::string name = sign ? "movsx" : "movzx";
        name += wide ? " eax" : " ax";
        name += word ? ",ss:m16" : ",ss:m8";
        auto &t = add(name, std::move(code));
        t.patches.push_back({VM_STACK + 0xfffe, {0x21,0x80}});
      }
    }

    for (int n : {1, 2, 4}) {
      Bytes code = {0x66,0xb8,0x80,0x81,0x82,0x83, 0x66,0xba,0xff,0xff,0xff,0xff};
      if (n == 4) code.push_back(0x66);
      code.insert(code.end(), {u8(n == 1 ? 0xf6 : 0xf7),0xe2});
      auto &t = add("mul" + std::to_string(n * 8), std::move(code));
      clear_undefined_flags(t, 0xd4); // SF, ZF, AF and PF
    }
    if (model_only || (leaf(7).ebx & bit_BMI2)) {
      for (bool w : {false, true}) {
        auto &t = add(w ? "mulx W1" : "mulx W0",
                      {0x66,0xba,0x78,0x56,0x34,0x92, 0xbf,0,4,
                       0x36,0xc4,0xe2,u8(w ? 0xfb : 0x7b),0xf6,0x1d}, vm86 ? 6 : 3);
        t.patches.push_back({VM_STACK + 0x400, {0xef,0xcd,0xab,0x89}});
      }
    }
  }
}

// Use the same writable data segment in both modes. The register stack is
// observed after INT3 or fault delivery, before any further x87 instruction.
static void add_x87_tests(std::vector<Test> &ts) {
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code) -> Test & {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name,
             {0x16,0x1f, 0xbf,0,4, 0xdb,0xe3}}; // push ss; pop ds; mov di,400h; fninit
      t.x87 = true;
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.code.insert(t.code.end(), code.begin(), code.end());
      return ts.emplace_back(std::move(t));
    };

    // SDM Vol.1 Figs. 8-9/10 and APM Vol.2 Figs. 11-4/5. Only
    // transferred fields can have unspecified bits, even on #GP.
    auto env32 = [&](Test &t, u16 pos = 0x400, unsigned bytes = 28) {
      t.env_addr = VM_STACK + pos;
      auto reserved = [&](unsigned i) {
        if (i + 2 <= bytes) t.env_undefined[i] = t.env_undefined[i + 1] = 0xff;
      };
      reserved(2);
      reserved(6);
      reserved(10);
      if (vm86) {
        reserved(14);
        reserved(22);
      } else {
        reserved(26);
      }
    };

    // ST(0)=+1 with OSFXSR clear. Both processors wrap 16-bit
    // effective addresses at 64 KiB, including the MXCSR at offset
    // 24 and the ST slots. With 67h the same range exceeds DS.
    Bytes fx(512);
    store<u16>(fx, 0, 0x077F);
    fx[4] = 1;
    store<u32>(fx, 24, 0x5F80);
    store<u64>(fx, 32, 1ULL << 63);
    store<u16>(fx, 40, 0x3FFF);
    add("fxrstor [di]", {0x0f,0xae,0x0d}).patches.push_back({VM_STACK + 0x400, fx});
    add("fxrstor then fxsave [di+200h]",
        {0x0f,0xae,0x0d, 0x0f,0xae,0x85,0,2}).patches.push_back({VM_STACK + 0x400, fx});
    add("fxsave [fff0h] wrap",
        {0x0f,0xae,0x0d, 0xbf,0xf0,0xff, 0x0f,0xae,0x05})
        .patches.push_back({VM_STACK + 0x400, fx});
    auto &wrap = add("fxrstor [fff0h] wrap", {0xbf,0xf0,0xff, 0x0f,0xae,0x0d});
    wrap.patches.push_back({VM_STACK + 0xfff0, Bytes(fx.begin(), fx.begin() + 16)});
    wrap.patches.push_back({VM_STACK, Bytes(fx.begin() + 16, fx.end())});
    for (u8 digit : {0,1}) {
      auto name = digit == 0 ? "fxsave" : "fxrstor";
      add(std::string(name) + " [di+1]", {0x0f,0xae,u8(0x45 + digit * 8),1}).vector = 13;
      add(std::string(name) + " [edi] beyond DS",
          {0x66,0xbf,0xf0,0xff,0,0, 0x67,0x0f,0xae,u8(0x07 + digit * 8)}).vector = 13;
    }

    // With native delivery enabled, 0/0 raises #MF at FWAIT only
    // when invalid is unmasked. A LOCK prefix has priority.
    for (bool pending : {false, true}) for (bool lock : {false, true}) {
      Bytes code{0xd9,0x2d, 0xd9,0xee, 0xd8,0xf0}; // fldcw [di]; fldz; fdiv st,st
      if (lock) code.push_back(0xf0);
      code.push_back(0x9b);
      auto &t = add(std::format("wait and writeback {}fwait IM={}", lock ? "lock " : "",
                                !pending), code);
      t.patches.push_back({VM_STACK + 0x400, {u8(pending ? 0x7e : 0x7f), 3}});
      t.vector = lock ? 6 : pending ? 16 : 3;
    }

    // FLDPI; FLD1 gives distinct operands and puts F2XM1 at its upper
    // endpoint. Both background fills reach each FCMOVcc unchanged.
    auto operands = [&](u8 op, u8 modrm) -> Test & {
      return add(std::format("x87 {:02x} {:02x}", op, modrm),
                 {0xd9,0xeb, 0xd9,0xe8, op,modrm});
    };
    for (u8 modrm : {0xe0,0xe1,0xf0,0xf6,0xff}) operands(0xd9, modrm);
    // FLD ST(1), FNOP, the seven constant loads, and D9 F2..FE
    // operations with both source registers nonempty.
    for (u8 modrm : {0xc1,0xd0,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,
                     0xf2,0xf3,0xf5,0xf7,0xf8,0xfa,0xfb,0xfc,0xfd,0xfe})
      operands(0xd9, modrm);
    add("finit", {0xd9,0xe8, 0x9b,0xdb,0xe3});
    add("fninit", {0xd9,0xe8, 0xdb,0xe3});

    for (u8 modrm : {0xc1,0xc9,0xe1,0xe9,0xf1,0xf9})
      for (u8 op : {0xd8,0xdc,0xde}) operands(op, modrm);
    for (u8 modrm : {0xd1,0xd9}) operands(0xd8, modrm);
    operands(0xde, 0xd9);
    operands(0xdd, 0xc1);
    for (u8 modrm : {0xc1,0xc9,0xd1,0xd9})
      for (u8 op : {0xda,0xdb}) operands(op, modrm);
    for (u8 modrm : {0xe9,0xf1})
      for (u8 op : {0xdb,0xdf}) operands(op, modrm);

    // [DI] with the default address size. Use -1.5 for m32fp/m64fp,
    // -65535 for m32int and +1 for m16int.
    for (u8 op : {0xd8,0xdc,0xda,0xde}) {
      for (u8 reg = 0; reg < 8; reg++) {
        auto &t = operands(op, u8(reg * 8 + 5));
        Bytes src = op == 0xd8 ? Bytes{0,0,0xc0,0xbf} :
                    op == 0xdc ? Bytes{0,0,0,0,0,0,0xf8,0xbf} : Bytes{1,0,0xff,0xff};
        t.patches.push_back({VM_STACK + 0x400, src});
      }
    }
    // FILD m16/m32/m64 and FLD m32/m64/m80. All use [DI].
    for (u8 op : {0xdf,0xdb})
      operands(op, 0x05).patches.push_back({VM_STACK + 0x400, {0xff,0xff,0xff,0x7f}});
    operands(0xdf, 0x2d).patches.push_back({VM_STACK + 0x400, {1,0,0,0,0,0,0,0x80}});
    operands(0xd9, 0x05).patches.push_back({VM_STACK + 0x400, {0,0,0xc0,0xbf}});
    operands(0xdd, 0x05).patches.push_back({VM_STACK + 0x400, {0,0,0,0,0,0,0xf8,0xbf}});
    operands(0xdb, 0x2d).patches.push_back({VM_STACK + 0x400, {0,0,0,0,0,0,0,0xc0,0xff,0xbf}});
    operands(0xd9, 0x2d).patches.push_back({VM_STACK + 0x400, {0x7f,0x0f}}); // FLDCW
    // FLDPI followed by FIST, FISTP or FISTTP at [DI+1].
    // CR4.OSFXSR is clear for all three instructions.
    for (u8 op : {0xdf,0xdb,0xdd}) {
      for (u8 modrm : {0x4d,0x55,0x5d,0x7d}) {
        if ((op == 0xdd && modrm != 0x4d) || (modrm == 0x7d && op != 0xdf)) continue;
        add(std::format("integer store {:02x} {:02x}", op, modrm),
            {0xd9,0xeb, op,modrm,1});
      }
    }
    if (!vm86) {
      // Load TOP=7 and mark R7 occupied. FRSTOR also loads +1.
      // A 94-byte FSAVE then fits exactly at FFA2h. An o32 save
      // faults in the middle of a field and leaves a partial image.
      for (bool wide : {false, true}) {
        Bytes prefix;
        if (wide) prefix.push_back(0x66);
        int stride = wide ? 4 : 2;
        Bytes image(7 * stride + 80);
        image[0] = 0x7f; image[1] = 3;
        image[stride + 1] = 0x38;
        image[2 * stride] = 0xff; image[2 * stride + 1] = 0x3f;
        image[7 * stride + 7] = 0x80;
        image[7 * stride + 8] = 0xff; image[7 * stride + 9] = 0x3f;
        auto restore = [&](const char *name, u8 op) {
          Bytes code = prefix;
          code.insert(code.end(), {op,0x25, 0x9b,0xdd,0x36,0xa2,0xff});
          add(std::format("{} o{}; fsave", name, wide ? 32 : 16), code)
              .patches.push_back({VM_STACK + 0x400, image});
        };
        restore("fldenv", 0xd9);
        restore("frstor", 0xdd);
      }
      // A field starting at offset 10000h wraps to 0, including
      // the high word of a register after its low eight bytes.
      add("o16 fnstenv wrap", {0xd9,0x36,0xfe,0xff});
      add("o16 fnsave wrap", {0xdd,0x36,0xea,0xff});
      env32(add("o32 fnsave wrap", {0x66,0xdd,0x36,0xe4,0xff}), 0xffe4);
      // Load FSW before a fault in FTW. FCW must retain its old value.
      for (u8 op : {0xd9,0xdd}) {
        auto &partial = add(op == 0xd9 ? "fldenv partial" : "frstor partial",
                            {op,0x26,0xfb,0xff});
        partial.patches.push_back({VM_STACK + 0xfffb, {0x7f,7,0,0x38,0xff}});
        partial.vector = 13;
      }
      add("o16 fnstenv; fnsave", {0xd9,0x35, 0xdd,0x75,14});
      auto &save = add("o32 fnsave segment limit", {0x66,0xdd,0x36,0xa2,0xff});
      save.vector = 13;
      env32(save, 0xffa2);
      auto &store = add("o32 fnstenv segment limit", {0x66,0xd9,0x36,0xf2,0xff});
      store.vector = 13;
      env32(store, 0xfff2, 12); // fourth dword crosses the segment limit
      // SDM Vol.1 Fig. 8-11 has two 16-bit offsets and no FOP.
      // Preserve checks on both selectors and the five zero bits.
      for (u8 op : {0xd9,0xdd}) {
        auto &t = add(op == 0xd9 ? "fldenv o16 to o32" : "frstor o16 to o32",
                      {op,0xa5,0,1, 0x66,op,0x35});
        t.patches.push_back({VM_STACK + 0x500,
                             {0x7f,3, 0,0, 0xff,0xff, 0xab,0xcd, 0,0, 0x12,0x34, 0,0}});
        env32(t);
        auto &mask = t.env_undefined;
        mask[14] = mask[15] = mask[22] = mask[23] = 0xff;
        mask[18] = 0xff;
        mask[19] = 0x07;
      }
    }
    operands(0xdf, 0x25).patches.push_back({VM_STACK + 0x400,
                                          {0x21,0x43,0x65,0x87,9,0,0,0,0,0x80}});
    operands(0xdf, 0x35);
    // The high word of an m80 operand has a separate offset.
    // With DI=fff8h it wraps to zero only for a 16-bit address size.
    const struct { const char *name; u8 op, reg; } forms[] = {
      {"fld",0xdb,5}, {"fstp",0xdb,7}, {"fbld",0xdf,4}, {"fbstp",0xdf,6}
    };
    for (auto [name, op, reg] : forms) {
      for (int avail : {7,8,9,10}) {
        for (bool a32 : {false, true}) {
          // Start stores with -1 to give both fields observable bits.
          Bytes code = {0xd9,0xe8, 0xd9,0xe0, 0x66,0xbf,u8(-avail),0xff,0,0};
          if (a32) code.push_back(0x67);
          code.insert(code.end(), {op, u8(8 * reg + (a32 ? 7 : 5))});
          auto &t = add(std::format("{} a{} last {} bytes of DS", name, a32 ? 32 : 16, avail), code);
          if (avail < 10 && (avail != 8 || a32)) t.vector = 13;
          if (reg < 6 && (avail == 8 || avail == 10)) {
            // Provide -1 in extended precision or in packed BCD.
            t.patches.push_back({VM_STACK + 0x10000 - avail, op == 0xdb ?
                                 Bytes{0,0,0,0,0,0,0,0x80} : Bytes{1,0,0,0,0,0,0,0}});
            t.patches.push_back({VM_STACK + (avail == 8 ? 0 : 0x10008 - avail),
                                 op == 0xdb ? Bytes{0xff,0xbf} : Bytes{0,0x80}});
          }
        }
      }
    }
    if (!vm86) {
      // CS is a readable user code segment. A store cannot use it.
      add("fbld cs:[di]", {0x2e,0xdf,0x25});
      add("fbstp cs:[di]", {0xd9,0xe8, 0x2e,0xdf,0x35}).vector = 13;
    }
    add("lock fabs", {0xd9,0xe8, 0xf0,0xd9,0xe1}).vector = 6;
    add("lock fbstp", {0xd9,0xe8, 0xf0,0xdf,0x35}).vector = 6;
    add("fnclex", {0xd9,0xee, 0xd8,0xf0, 0xdb,0xe2});
    add("fclex", {0xd9,0xee, 0xd8,0xf0, 0x9b,0xdb,0xe2});

    if (vm86) {
      // A pending divide-by-zero forces FIP, FDP and FOP to be
      // recorded on both CPUs. In VM86 each address includes the
      // real-mode segment base, split around FOP or a zero field.
      for (bool small : {true, false}) {
        Bytes code{0xd9,0x6d,0x40, 0xd9,0xe8, 0xde,0x75,0x44}; // fldcw; fld1; fidiv
        if (!small) code.push_back(0x66);
        code.insert(code.end(), {0xd9,0x35}); // fnstenv [di]
        auto &pending = add(small ? "fnstenv m14 pending" : "fnstenv m28 pending", code);
        pending.patches.push_back({VM_STACK + 0x440, {0x7b,3,0,0,0,0}});
        if (!small) env32(pending);

        // Saving with the other operand size tests both directions.
        // Each nonzero address portion has its own distinctive bits.
        Bytes env = small ?
          Bytes{0x7f,3, 0,0, 0xff,0xff, 0xab,0xcd, 0x13,0x71, 0x12,0x34, 0,0x90} :
          Bytes{0x7f,3,0,0, 0,0,0,0, 0xff,0xff,0,0, 0xab,0xcd,0,0, 0x13,0x71,0x34,2,
                0x12,0x34,0,0, 0,0x90,0x56,4};
        // Compare the whole pointer immediately after FILD, including
        // the offset retained by FDP_EXCPTN_ONLY. After a subsequent
        // FLD1 the SDM (Vol.1 §8.1.8) leaves the data pointer open.
        for (bool reg : {false, true}) for (bool load : {false, true}) {
          Bytes seq;
          if (load) {
            if (!small) seq.push_back(0x66);
            seq.insert(seq.end(), {0xd9,0xa5,0,1}); // fldenv [di+100h]
          }
          seq.insert(seq.end(), {0xdb,0x45,0x44}); // fild [di+44h]
          if (reg) seq.insert(seq.end(), {0xd9,0xe8}); // fld1
          if (!small) seq.push_back(0x66);
          seq.insert(seq.end(), {0xd9,0x35}); // fnstenv [di]
          auto name = std::format("fnstenv o{} data pointer after {} and fild{}",
                                  small ? 16 : 32, load ? "fldenv" : "fninit",
                                  reg ? " and fld1" : "");
          auto &t = add(name, seq);
          if (!small) env32(t);
          if (reg && !__builtin_cpu_is("amd")) {
            t.env_addr = VM_STACK + 0x400;
            auto &mask = t.env_undefined;
            if (small) {
              mask[10] = mask[11] = 0xff;
              mask[13] = 0xf0;
            } else {
              mask[20] = mask[21] = 0xff;
              mask[25] = 0xf0;
              mask[26] = 0xff;
              mask[27] = 0x0f;
            }
          }
          t.patches.push_back({VM_STACK + 0x444, {1,0,0,0}});
          if (load) t.patches.push_back({VM_STACK + 0x500, env});
        }
        env.resize(env.size() + 80, 0);
        for (bool regs : {false, true}) {
          for (bool convert : {false, true}) {
            u8 op = regs ? 0xdd : 0xd9;
            Bytes seq;
            if (!small) seq.push_back(0x66);
            seq.insert(seq.end(), {op,0xa5,0x00,0x01}); // fldenv / frstor [di+100h]
            if (small == convert) seq.push_back(0x66);
            seq.insert(seq.end(), {op,0x35}); // fnstenv / fnsave [di]
            auto name = std::format("{} o{} to o{}", regs ? "frstor" : "fldenv",
                                    small ? 16 : 32, small == convert ? 32 : 16);
            auto &t = add(name, seq);
            t.patches.push_back({VM_STACK + 0x500, env});
            if (small == convert) {
              env32(t);
              if (small) {
                // Bits 31:20 are absent in a 14-byte environment.
                // Retain comparison of the top zero nibble and FOP.
                t.env_undefined[18] = t.env_undefined[26] = 0xff;
                t.env_undefined[19] = t.env_undefined[27] = 0x0f;
              }
            }
          }
        }
      }
    }

    // Wait and no-wait control stores. Seed C1 and TOP before the
    // store and compare the entire destination and live x87 state.
    for (bool wait : {false, true}) {
      for (auto [op, rm] : {std::pair{0xd9,0x3d}, {0xdd,0x3d}, {0xdf,0xe0}}) {
        Bytes seq = {0xd9,0xe8,0xd9,0xe0,0xd9,0xe5}; // fld1; fchs; fxam
        if (wait) seq.push_back(0x9b);
        seq.insert(seq.end(), {u8(op),u8(rm)});
        add(std::format("{}{:02x} {:02x}", wait ? "fwait " : "", op, rm), seq);
      }
    }
    for (u8 op : {0xd9,0xdd})
      for (u8 rm : {0x15,0x1d}) operands(op, rm);
    operands(0xdb,0x3d);
    for (u8 rm : {0xd1,0xd9,0xe1,0xe9}) operands(0xdd, rm);
    operands(0xda,0xe9);
    for (u8 rm : {0xc9,0xe4,0xe5,0xf1,0xf4}) operands(0xd9, rm);
    add("fyl2xp1 with x=0", {0xd9,0xeb, 0xd9,0xee, 0xd9,0xf9});
  }
}

static void add_wait_tests(std::vector<Test> &ts, bool model_only) {
  bool waitpkg = model_only || (leaf(7).ecx & (1u << 5));
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vec) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.has_waitpkg = waitpkg;
      t.vector = vec;
      ts.push_back(std::move(t));
    };

    // Preserve incoming flags while setting EDX:EAX to a past deadline.
    Bytes deadline{0x66,0xb8,0,0,0,0, 0x66,0xba,0,0,0,0};
    for (bool pause : {false, true}) for (bool tsd : {false, true})
    for (u32 ctl : {0U, 1U, 2U, 0x80000000U}) {
      auto code = deadline;
      code.insert(code.end(), {0x66,0xbb,u8(ctl),0,0,u8(ctl >> 24),
                               u8(pause ? 0x66 : 0xf2),0x0f,0xae,0xf3});
      add(std::format("{} TSD={} ctl={:#x}", pause ? "TPAUSE" : "UMWAIT", tsd, ctl),
          code, !waitpkg ? 6 : (tsd || ctl > 1) ? 13 : 3);
      if (tsd) ts.back().cr4 |= 1u << 2;
    }
    for (bool a32 : {false, true}) for (bool tsd : {false, true}) {
      Bytes code{0x66,0xbf,0,4,0,0}; // mov edi,400h
      if (a32) code.push_back(0x67);
      code.insert(code.end(), {0x36,0xf3,0x0f,0xae,0xf7});
      add(std::format("UMONITOR ss:a{} TSD={}", a32 ? 32 : 16, tsd), code, waitpkg ? 3 : 6);
      if (tsd) ts.back().cr4 |= 1u << 2;
    }
    // The SDM specifies byte-load checks. Keep the model-only
    // checks for #GP and #SS. The Xeon KVM guest ignores the limit,
    // just as it completes on an unmapped address in 64-bit mode.
    for (bool ss : {false, true}) {
      Bytes code{0x16,0x1f, 0x66,0xbf,0,0,1,0, // push ss; pop ds; mov edi,10000h
                 0x67,u8(ss ? 0x36 : 0x3e),0xf3,0x0f,0xae,0xf7};
      bool ignore_limit = !model_only && __builtin_cpu_is("intel");
      add(ss ? "UMONITOR over SS" : "UMONITOR over DS", code,
          !waitpkg ? 6 : ignore_limit ? 3 : ss ? 12 : 13);
    }
    for (bool read : {false, true}) {
      std::string name = read ? "URDMSR" : "UWRMSR";
      add(name + " register", {u8(read ? 0xf2 : 0xf3),0x0f,0x38,0xf8,0xca}, 6);
      add(name + " immediate", {0xc4,0xe7,u8(read ? 0x7b : 0x7a),0xf8,0xc2,1,0x1b,0,0}, 6);
    }
  }
}

// CET is disabled in this guest. The Xeon still decodes RTM while
// forcing every XBEGIN onto the fallback path with zero status.
static void add_tsx_tests(std::vector<Test> &ts, bool model_only) {
  auto profile = model_only ? TsxProfile{} : host_tsx_profile();
  for (bool vm86 : {false, true}) {
    auto add = [&](std::string name, Bytes code, unsigned vec = 6) -> Test & {
      Test t{(vm86 ? "vm86 TSX " : "protected16 TSX ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vec;
      return ts.emplace_back(std::move(t));
    };
    add("WRSSD", {0x0f,0x38,0xf6,0x06,0xff,0xff});
    add("WRUSSD", {0x66,0x0f,0x38,0xf5,0x06,0xff,0xff});
    if (!profile.advertised) {
      auto ok = profile.force_abort ? 3 : 6;
      add("XABORT", {0xc6,0xf8,0x5a}, ok);
      add("XBEGIN rel16", {0xc7,0xf8,2,0,0x0f,0x0b}, ok);
      add("XBEGIN rel32", {0x66,0xc7,0xf8,2,0,0,0,0x0f,0x0b}, ok);
      add("XBEGIN CS limit", {0x66,0xc7,0xf8,0,0,1,0}, profile.force_abort ? 13 : 6);
      // With the last instruction byte at FFFFh, a negative rel16
      // returns inside CS. A zero displacement must not wrap to IP 0.
      for (bool back : {false, true}) {
        auto &t = add(back ? "XBEGIN back from CS end" : "XBEGIN past CS end",
                      {0xc7, 0xf8, u8(back ? 0xf0 : 0), u8(back ? 0xff : 0)},
                      profile.force_abort && !back ? 13 : ok);
        t.ip = 0xfffc;
        t.patches.push_back({VM_CODE + 0xfff0, {0xcc}});
        t.patches.push_back({VM_CODE, {0xcc}});
      }
      add("XEND", {0x0f,1,0xd5}, profile.force_abort ? 13 : 6);
      add("XTEST", {0x0f,1,0xd6}, ok);
    }
    add("XSUSLDTRK", {0xf2,0x0f,1,0xe8}, profile.load_tracking ? 3 : 6);
    add("XRESLDTRK", {0xf2,0x0f,1,0xe9}, profile.load_tracking ? 3 : 6);
    for (u8 hint : {0xf2, 0xf3}) {
      // push ss, pop ds. XCHG takes an implicit lock.
      add(hint == 0xf2 ? "XACQUIRE" : "XRELEASE",
          {0x16,0x1f,hint,0xf0,0x01,0x06,0,4,hint,0x87,0x06,0,4}, 3);
    }
    add("XRELEASE MOV", {0x16,0x1f,0xf3,0xc7,0x06,0,4,0x34,0x12}, 3);
    // The final displacement byte lies beyond CS.limit. With the
    // whole encoding in range, #UD precedes the data #SS.
    add("F3 LOCK MOV at CS limit", {0xf3,0xf0,0x89,0x06,0xff}, 13).ip = 0xfffb;
    add("F3 LOCK MOV beyond SS limit", {0x36,0xf3,0xf0,0x89,0x06,0xff,0xff});
  }
}

// Exercise the disabled CET and UINTR encodings at CPL3 alongside
// the unprefixed SERIALIZE. RSM is invalid outside SMM.
static void add_system_store_tests(std::vector<Test> &ts, bool model_only) {
  bool serialize = model_only || (leaf(7).edx & (1u << 14));
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vector = 3) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.has_serialize = serialize;
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    add("RSM outside SMM", {0x0f,0xaa}, 6);
    add("RSTORSSP over limit", {0xf3,0x0f,1,0x2e,0xff,0xff}, 6);
    add("SAVEPREVSSP", {0xf3,0x0f,1,0xea}, 6);
    add("SETSSBSY", {0xf3,0x0f,1,0xe8}, 6);
    add("SENDUIPI", {0xf3,0x0f,0xc7,0xf7}, 6);
    add("SERIALIZE", {0x0f,1,0xe8}, serialize ? 3 : 6);
    add("66 SERIALIZE", {0x66,0x0f,1,0xe8}, 6);
    add("LOCK SERIALIZE", {0xf0,0x0f,1,0xe8}, 6);

    // The limit and base use separate address calculations. At
    // FFFEh the second field starts at zero with a 16-bit address.
    for (bool idt : {false, true}) for (bool wide : {false, true}) {
      auto store = [&](u16 off, unsigned vec) {
        Bytes code{0x36,0x0f,1,u8(idt ? 0x0e : 6),u8(off),u8(off >> 8)};
        if (wide) code.insert(code.begin(), 0x66);
        add(std::format("{} o{} ss:[{:04x}]", idt ? "SIDT" : "SGDT", wide ? 32 : 16, off),
            code, vec);
      };
      store(0x0401, 3);
      store(0xfffa, 3);
      store(0xfffb, 12);
      store(0xfffe, 3);
      store(0xffff, 12);
      if (!wide && (model_only || (leaf(7).ecx & (1u << 2)))) {
        // UMIP rejects both a valid store and an operand which would
        // otherwise fault on the second field after writing the first.
        for (u16 off : {0x0400, 0xfffb}) {
          store(off, 13);
          ts.back().name += " UMIP";
          ts.back().cr4 |= 1u << 11;
        }
      }
    }
  }
}

static void add_invalidate_tests(std::vector<Test> &ts, bool model_only) {
  bool invpcid = model_only || (leaf(7).ebx & (1u << 10));
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes code, unsigned vector) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    add("INVD", {0x0f,0x08}, 13);
    add("INVLPG [0]", {0x0f,0x01,0x3e,0,0}, 13);
    add("LOCK INVLPG [0]", {0xf0,0x0f,0x01,0x3e,0,0}, 6);
    // APM Vol. 3 p. 402 lists #UD in VM86. Both hosts deliver
    // #GP(0) as in SDM Vol. 2A p. 3-489.
    if (invpcid)
      add("INVPCID eax,[0]", {0x66,0x0f,0x38,0x82,0x06,0,0}, 13);
    add("INVPCID eax,edi", {0x66,0x0f,0x38,0x82,0xc7}, 6);
  }
}

// Explicit memory reads use address size. The implicit destination
// always uses SS.B, including when both operands could fault.
static void add_push_tests(std::vector<Test> &ts) {
  for (bool vm86 : {true, false}) for (bool ss32 : {false, true}) {
    if (vm86 && ss32) continue;
    for (int slot : {2, 4}) {
      auto add = [&](std::string op, Bytes code, unsigned vector = 3,
                     u32 sp = 0xff00) -> Test & {
        auto name = std::format("{} push{} {}", vm86 ? "vm86" : ss32 ? "ss32" : "ss16",
                                slot * 8, op);
        if (slot == 4) code.insert(code.begin(), 0x66);
        Test t{name, std::move(code)};
        if (!vm86) {
          t.flags &= ~VM_FLAG;
          t.vm86_frame = false;
          t.user_stack32 = ss32;
        }
        t.sp = (ss32 ? 0 : 0x12340000) | sp;
        t.vector = vector;
        return ts.emplace_back(std::move(t));
      };
      for (int sp = 0; sp <= slot; sp++) {
        bool over = sp < slot && (ss32 || sp != 0);
        add(std::format("SP={}", sp), {0x54}, over ? 12 : 3, sp);
      }
      add("ModRM SP", {0xff,0xf4});
      add("imm8", {0x6a,0x80});
      add("immediate", slot == 2 ? Bytes{0x68,0x04,0x80} : Bytes{0x68,0x04,0x03,0x02,0x80});
      auto &top = add("[esp]", {0x67,0xff,0x34,0x24});
      top.sp = 0xff00;
      top.patches.push_back({VM_STACK + top.sp, {0x21,0x43,0x65,0x87}});
      if (!ss32) {
        // A protected-mode IRETD to SS.B=0 installs only SP.
        auto &far = add("[esp] over limit", {0x67,0xff,0x34,0x24}, 12);
        far.code.insert(far.code.begin(), {0x66,0xbc,0x00,0xff,0x34,0x12});
      }
      add("SS source over limit", {0x36,0xff,0x36,0xff,0xff}, 12);
      add("CS source before #SS", {0x2e,0xff,0x36,0xff,0xff}, 13, 1);
      add("LOCK memory", {0xf0,0xff,0x36,0xff,0xff}, 6, 1);
      add("LOCK flags", {0xf0,0x9c}, 6, 1);
      add("LOCK all", {0xf0,0x60}, 6, 1);
      auto &page = add("flags #PF", {0x9c}, 14);
      page.error = 6;
      page.patches.push_back({PT + ((VM_STACK >> 12) + 15) * 4, Bytes(4)});
      for (bool invalid_sp : {false, true}) {
        auto &t = add(invalid_sp ? "source #PF before #SS" : "source #PF before #PF",
                      {0x2e,0xff,0x36,0x00,0x10}, 14, invalid_sp ? 1 : 0xff00);
        t.error = 4;
        t.patches.push_back({PT + ((VM_CODE >> 12) + 1) * 4, Bytes(4)});
        t.patches.push_back({PT + ((VM_STACK >> 12) + 15) * 4, Bytes(4)});
      }
      if (!vm86) {
        add("null DS", {0xff,0x36,0,1}, 13);
        // PVI must not substitute VIF for IF on PUSHF.
        auto &pvi = add("PVI", {0x9c});
        pvi.cr4 = 2;
        pvi.flags = VIF_FLAG | 2;
        continue;
      }
      add("DS source", {0xff,0x36,0,1});
      // SDM Vol. 2B pp. 4-528–529. Force IF != VIF. A VM86 privilege
      // fault precedes #SS, while permitted pushes check the stack.
      for (u32 iopl : {1u, 2u, 3u}) for (bool vme : {false, true})
      for (bool vif : {false, true}) for (bool over : {false, true}) {
        bool gp = iopl < 3 && (!vme || slot == 4);
        auto desc = std::format("flags IOPL={} VME={} VIF={} over={}", iopl, vme, vif, over);
        auto &t = add(desc, {0x9c}, gp ? 13 : over ? 12 : 3, over ? 1 : 0xff00);
        t.cr4 = vme;
        t.flags = VM_FLAG | 2 | (iopl << 12) | (vif ? VIF_FLAG : (1 << 9)) | (1u << 16);
      }
    }
  }
}

// PUSHA and PUSHAD wrap between stack slots. A fault retains earlier
// stores and the initial SP. A distinct pattern in each register also
// checks the order and the full ESP saved with a 16-bit stack.
static void add_pusha_tests(std::vector<Test> &ts) {
  for (bool vm86 : {true,false}) for (bool ss32 : {false,true}) {
    if (vm86 && ss32) continue;
    for (int slot : {2,4}) {
      auto add = [&](int sp, unsigned vector, int hole = -1) {
        auto name = std::format("{} pushall {} SP={:04x} hole={}",
                                vm86 ? "vm86" : ss32 ? "ss32" : "ss16", slot * 8, sp, hole);
        Test t{name, {}};
        if (!vm86) {
          t.flags &= ~VM_FLAG;
          t.vm86_frame = false;
          t.user_stack32 = ss32;
        }
        t.sp = (ss32 ? 0 : 0x12340000) | sp;
        for (int r = 0; r < 8; r++)
          if (r != 4)
            t.code.insert(t.code.end(), {0x66, u8(0xb8 + r), u8(0x10 + r), u8(0x20 + r),
                                         u8(0x30 + r), u8(0x40 + r)});
        if (slot == 4) t.code.push_back(0x66);
        t.code.push_back(0x60);
        t.vector = vector;
        if (hole >= 0) {
          t.error = 6; // user write to a nonpresent page
          t.patches.push_back({PT + ((VM_STACK >> 12) + hole) * 4, Bytes(4)});
        }
        ts.push_back(std::move(t));
      };
      for (int sp = 0; sp <= 8 * slot; sp++) {
        bool over = sp < 8 * slot && (ss32 || sp % slot != 0);
        add(sp, over ? 12 : 3);
      }
      // Missing lower page, then a missing upper page. Include a
      // store that straddles the boundary in each direction.
      for (int i = 0; i < 8; i++) add(0x1000 + i * slot, 14, 0);
      add(0x1001 + 4 * slot, 14, 0);
      add(0x1001, 14, 1);
    }
  }
}

// SDM Vol.2A pp.3-467–472. Only CD consults the VME bitmap.
// Only F1 bypasses the gate DPL check.
static void add_vm86_int_tests(std::vector<Test> &ts) {
  auto gate = [&](std::string name, Bytes op, u8 vec, u8 attr, unsigned vector, u32 error = 0)
      -> Test & {
    Test t{"VM86 INT " + name, std::move(op)};
    t.cr4 = 1;
    t.flags = VM_FLAG | 2;
    t.vector = vector;
    t.error = error;
    t.patches.push_back({IDT + 8 * vec + 5, {attr}});
    t.patches.push_back({TSS + IO_MAP - 32, {0}});
    t.patches.push_back({4U * vec, {0,4,0,0x20}});
    t.patches.push_back({VM_CODE + 0x400, {0x0f,0x0b}}); // UD2 identifies redirection
    return ts.emplace_back(std::move(t));
  };
  gate("F1 DPL0", {0xf1}, 1, 0x8e, 1);
  gate("F1 absent", {0xf1}, 1, 0x0e, 11, 11);
  gate("CC DPL0 absent", {0xcc}, 3, 0x0e, 13, 26);
  gate("CE trap", {0xce}, 4, 0xef, 4).flags |= 0xa00; // IF=OF=1
  for (u8 vec : {1, 3, 4})
    gate("CD redirected " + std::to_string(vec), {0xcd,vec}, vec, 0x0e, 6);
  // With the bitmap bit set, check IOPL before the IDT.
  gate("low IOPL", {0xcd,0x21}, 0x21, 0x6e, 13);
  gate("absent gate", {0xcd,0x21}, 0x21, 0x6e, 11, 0x10a).flags |= 0x3000;
  gate("S=1 before P", {0xcd,0x21}, 0x21, 0x7e, 13, 0x10a).flags |= 0x3000;

  // P=0 with three different reasons to reject the target. Both
  // hosts check for code first. The VM86 checks have different priority.
  for (u8 access : {0x12, 0x1a, 0x1e, 0x3a}) {
    const bool gp = access == 0x12 || (access != 0x1a && __builtin_cpu_is("amd"));
    auto &t = gate(std::format("absent target {:x}", access), {0xcd,0x21},
                   0x21, 0xee, gp ? 13 : 11, 0x18);
    t.flags |= 0x3000;
    // TR is already cached. Use its GDT slot for the target.
    t.patches.push_back({IDT + 8 * 0x21 + 2, {0x1b}});
    t.patches.push_back({GDT + 24, {0xff,0xff,0,0,0,access,0xcf,0}});
  }
}

static void add_vme_redirect_tests(std::vector<Test> &ts) {
  // APM Vol.3 INT_N_VIRTUAL. Deliver CD 21 through the IVT to an
  // INT3, leaving the three original word pushes in guest memory.
  auto redirect = [&](std::string name, u16 sp, unsigned vector = 3) -> Test & {
    Test t{"VME INT " + name, {0xcd,0x21}};
    t.cr4 = 1;
    t.flags = VM_FLAG | VIF_FLAG | 2;
    t.sp = 0x12340000 | sp;
    t.vector = vector;
    t.patches.push_back({TSS + IO_MAP - 32 + 4, {0xfd}});
    t.patches.push_back({0x21 * 4, {0,4,0,0x20}});
    t.patches.push_back({VM_CODE + 0x400, {0xcc}});
    return ts.emplace_back(std::move(t));
  };
  // Wrap between slots is allowed. A word at FFFFh faults without
  // undoing any earlier stores or committing SP.
  for (u16 sp : {2, 3, 4, 5})
    redirect("SP=" + std::to_string(sp), sp, sp & 1 ? 12 : 3);
  auto &pf = redirect("CS push #PF", 0x1002, 14);
  pf.error = 6;
  pf.patches.push_back({PT + (VM_STACK >> 12) * 4, {0,0,0,0}});
  // With SS=0, the return IP overwrites IVT[21h]. A late read would
  // branch back to the UD2 following CD 21 instead of the IVT target.
  auto &alias = redirect("IVT overlap", 0x8a);
  alias.patches.push_back({ENTRY_SP + 16, {0,0}});
  alias.patches.push_back({VM_CODE + 0x102, {0x0f,0x0b}});
  // Vector 21h selects the byte at I/O-map base - 32 + 4.
  for (u8 base : {27, 28}) {
    auto &t = redirect("I/O map=" + std::to_string(base), 0xff00, base == 28 ? 3 : 13);
    t.patches.push_back({TSS + 102, {base,0}});
  }
}

static std::vector<Test> tests(bool model_only) {
  std::vector<Test> ts;
  add_invalidate_tests(ts, model_only);
  add_tsx_tests(ts, model_only);
  add_system_store_tests(ts, model_only);
  add_wait_tests(ts, model_only);
  add_arithmetic_tests(ts, model_only);
  add_push_tests(ts);
  add_pusha_tests(ts);
  add_bound_tests(ts);
  add_far_pointer_wrap_tests(ts);
  add_extension_tests(ts, model_only);
  add_x87_tests(ts);
  ts.push_back({"nop", {0x90}});
  for (bool vm86 : {true, false}) {
    auto check = [&](std::string name, Bytes code, unsigned vector) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, code};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    check("pause", {0xf3,0x90}, 3);
    check("lock pause", {0xf0,0xf3,0x90}, 6);
    check("pbndkb", {0x0f,0x01,0xc7}, 6);
  }
  // MOVNTI does not have a 16-bit data operand. Use four different
  // bytes to make a partial store visible even without a fault.
  for (bool vm86 : {false, true}) for (bool p66 : {false, true}) {
    for (int end : {0x400, 0xfffc, 0xfffd}) {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + (p66 ? "66 " : "") +
             "movnti [di],eax at " + std::to_string(end), {}};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
        t.code = {0x16, 0x1f}; // push ss; pop ds (writable)
      }
      t.code.insert(t.code.end(), {0xbf, u8(end), u8(end >> 8),
                                    0x66, 0xb8, 0x12, 0x34, 0x56, 0x78});
      if (p66) t.code.push_back(0x66);
      t.code.insert(t.code.end(), {0x0f, 0xc3, 0x05});
      if (p66) t.vector = 6;
      else if (end == 0xfffd) t.vector = 13;
      ts.push_back(std::move(t));
    }
  }
  // AMX and user interrupts require 64-bit mode. Use a32 to encode
  // real SIB operands even with 16-bit address defaults.
  for (bool vm86 : {false, true}) {
    auto ud = [&](const char *name, Bytes code) {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name + " #UD", code};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = 6;
      ts.push_back(std::move(t));
    };
    ud("tcmmimfp16ps", {0xc4,0xe2,0x69,0x6c,0xc1});
    ud("tcmmrlfp16ps", {0xc4,0xe2,0x68,0x6c,0xc1});
    ud("tdpbf16ps",    {0xc4,0xe2,0x6a,0x5c,0xc1});
    ud("tdpbssd",      {0xc4,0xe2,0x6b,0x5e,0xc1});
    ud("tdpbsud",      {0xc4,0xe2,0x6a,0x5e,0xc1});
    ud("tdpbusd",      {0xc4,0xe2,0x69,0x5e,0xc1});
    ud("tdpbuud",      {0xc4,0xe2,0x68,0x5e,0xc1});
    ud("tdpfp16ps",    {0xc4,0xe2,0x6b,0x5c,0xc1});
    ud("tileloadd",    {0x67,0xc4,0xe2,0x7b,0x4b,0x04,0x0e});
    ud("tileloaddt1",  {0x67,0xc4,0xe2,0x79,0x4b,0x04,0x0e});
    ud("tilerelease",  {0xc4,0xe2,0x78,0x49,0xc0});
    ud("tilestored",   {0x67,0xc4,0xe2,0x7a,0x4b,0x04,0x0e});
    ud("tilezero",     {0xc4,0xe2,0x7b,0x49,0xc0});
    ud("testui",       {0xf3,0x0f,0x01,0xed});
    ud("uiret",        {0xf3,0x0f,0x01,0xec});
  }
  // With MONITOR disabled, both 16-bit user contexts take #UD.
  // Keep the address valid and clear extensions and hints. For the
  // separate KVM behavior at CPL0 see docs/review-load.md.
  for (bool vm86 : {false, true}) for (bool a32 : {false, true}) {
    Test t{std::string(vm86 ? "vm86" : "protected16") + (a32 ? " monitor a32" : " monitor a16"), {}};
    if (!vm86) {
      t.flags &= ~VM_FLAG;
      t.vm86_frame = false;
      t.code = {0x0e, 0x1f}; // push cs; pop ds
    }
    t.code.insert(t.code.end(), {0x66,0xb8,0,4,0,0,                 // mov eax,0x400
                                 0x66,0x31,0xc9, 0x66,0x31,0xd2}); // zero ecx and edx
    if (a32) t.code.push_back(0x67);
    t.code.insert(t.code.end(), {0x0f, 0x01, 0xc8});
    t.vector = 6;
    ts.push_back(std::move(t));
  }
  // Distinguish the interrupted ESP from the TSS's ESP0. Both AMD and
  // Intel preserve ESP[31:16] when the monitor stack has SS.B clear.
  Test high{"16-bit monitor stack preserves ESP[31:16]", {0x90}};
  high.kernel_stack_limit = 0xffff;
  high.kernel_stack_flags = 0;
  high.kernel_sp = 0x5678a000;
  ts.push_back(high);
  // Change ESP after IRETD, then take #GP(0) with an error-code slot.
  high.name = "16-bit monitor stack after MOV ESP and HLT";
  high.code = {0x66, 0xbc, 0x00, 0xfe, 0xbc, 0x9a, 0xf4};
  high.vector = 13;
  ts.push_back(high);
  for (bool wide : {false, true}) {
    Test t{"descriptor accessed on monitor entry wide=" + std::to_string(wide), {0x90}};
    t.gate_type = wide ? 0xe : 0x6;
    t.kernel_stack_access = 0x92;
    t.kernel_stack_flags = wide ? 0xc : 0;
    t.kernel_stack_limit = wide ? 0xfffff : 0xffff;
    t.patches.push_back({GDT + 13, {0x9a}});
    t.check_descriptor_accessed = true;
    ts.push_back(t);
  }

  ts.push_back({"VIF/VIP survive monitor entry", {0x90}});
  ts.back().flags |= VIF_FLAG | VIP_FLAG;
  add_set_tests(ts, model_only);
  add_rotate_tests(ts, model_only);
  add_bit_string_tests(ts);
  ts.push_back({"16-bit arithmetic", {0xb8,0xff,0x7f, 0x05,0x01,0x00}});
  ts.push_back({"32-bit arithmetic", {0x66,0xb8,0xff,0xff,0xff,0x7f, 0x66,0x40}});
  ts.push_back({"DS memory", {0xa1,0x00,0x01}});
  add_iret_boundary_tests(ts);
  add_iret_nmi_tests(ts);
  add_iret_fault_tests(ts);
  add_gate_tests(ts, false);
  add_task_tests(ts, false);
  if (model_only) add_task_tests(ts, true);
  if (model_only) add_gate_tests(ts, true);
  add_return_tests(ts);
  add_compare_tests(ts);
  add_test_and_ud_tests(ts, model_only);
  add_legacy_size_tests(ts, model_only);
  ts.push_back({"32-bit address/operand", {0x67,0x66,0xa1,0x00,0x01,0,0}});
  ts.push_back({"null data segment", {0xb8,0,0, 0x8e,0xd8, 0xa1,0,0}});
  ts.push_back({"segment low bits are address bits", {0xb8,0x07,0x50, 0x8e,0xd8, 0xa1,0x90,0}});
  ts.push_back({"FS/GS loads", {0xb8,0x07,0x50, 0x8e,0xe0, 0x8e,0xe8,
                                0x64,0xa1,0x90,0, 0x65,0x8b,0x1e,0x90,0}});
  ts.push_back({"push/pop 16", {0x68,0x34,0x12, 0x58}});
  ts.push_back({"push/pop 32", {0x66,0x68,0x78,0x56,0x34,0x12, 0x66,0x58}});
  ts.push_back({"16-bit stack wrap", {0x68,0x34,0x12, 0x58}});
  ts.back().sp = 0xabcd0000;
  add_enter_tests(ts);
  ts.push_back({"MOVS", {0xbe,0,1, 0xbf,0,2, 0xfc, 0xa5}});
  ts.push_back({"REP MOVS", {0xbe,0,1, 0xbf,0,2, 0xb9,2,0, 0xfc, 0xf3,0xa5}});
  for (u8 op : {0xa4, 0xa5, 0xac, 0xad})
  for (bool wide : {false, true}) for (bool memory : {false, true})
  for (u8 count : {0, 1, 5, 16, 32, 33}) {
    Test t{"double shift opcode=" + std::to_string(op) +
           " wide=" + std::to_string(wide) + " memory=" + std::to_string(memory) +
           " count=" + std::to_string(count),
           {0x66,0xb8,1,0x80,0x34,0x12, 0xba,0xef,0xcd,
            0xb9,count,0, 0xbf,0,2}};
    if (wide) t.code.push_back(0x66);
    t.code.insert(t.code.end(), {0x0f, op, u8(memory ? 0x15 : 0xd0)});
    if (!(op & 1)) t.code.push_back(count);
    // AF and (above one bit) OF are undefined for a nonzero count.
    if (unsigned n = count % 32) clear_undefined_flags(t, n == 1 ? 0x10 : 0x810);
    t.patches.push_back({0x50200, {1,0x80,0x34,0x12,0x55,0x66,0x77,0x88}});
    ts.push_back(t);
  }
  for (u8 op : {0xa4, 0xa5, 0xaa, 0xab, 0xac, 0xad})
  for (bool wide : {false, true}) for (bool backward : {false, true}) {
    Test t{"F2 string opcode=" + std::to_string(op) +
           " wide=" + std::to_string(wide) + " DF=" + std::to_string(backward),
           {0xbe,0,1, 0xbf,0,2, 0xb9,3,0, u8(backward ? 0xfd : 0xfc)}};
    if (wide) t.code.push_back(0x66);
    t.code.insert(t.code.end(), {0xf2, op});
    ts.push_back(t);
  }
  ts.push_back({"CS selector zero", {0x90}});
  ts.back().cs = 0;
  ts.push_back({"far jump", {0xea,0x00,0x04,0x01,0x20}});
  ts.back().patches.push_back({0x20410, {0xcc}});
  ts.push_back({"far call/return", {0x9a,0x00,0x04,0x01,0x20}});
  ts.back().patches.push_back({0x20410, {0xcb}});
  for (bool vm86 : {true, false}) {
    auto add_transfer = [&](std::string name, Bytes code, unsigned vector = 3) -> Test & {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      // Terminate at the out-of-range destination if the branch
      // erroneously succeeds. The saved IP will identify the failure.
      if (vector == 13) t.patches.push_back({VM_CODE + 0x10000, {0xcc}});
      ts.push_back(std::move(t));
      return ts.back();
    };
    u8 sel = vm86 ? 0 : 0x23;
    u8 high = vm86 ? 0x20 : 0;
    // A zero condition image and OF=PF=ZF=CF=1 with SF=0 invert
    // all sixteen predicates. A taken branch skips MOV AL,5Ah.
    for (u8 cc = 0; cc < 16; ++cc) {
      for (bool set : {false, true}) for (int width : {8, 16, 32}) {
        Bytes code = {0x68, u8(set ? 0x45 : 0), u8(set ? 8 : 0), 0x9d}; // push; popf
        if (width == 32) code.push_back(0x66);
        if (width != 8) code.push_back(0x0f);
        code.push_back((width == 8 ? 0x70 : 0x80) + cc);
        code.push_back(2);
        code.resize(code.size() + width / 8 - 1);
        code.insert(code.end(), {0xb0,0x5a});
        add_transfer(std::format("jcc {:x} rel{} set={}", cc, width, set), code);
      }
    }
    for (bool a32 : {false, true}) for (bool o32 : {false, true}) {
      // ECX = 10000h. JCXZ branches and JECXZ falls through.
      Bytes code = {0x66,0xb9,0,0,1,0};
      if (a32) code.push_back(0x67);
      if (o32) code.push_back(0x66);
      code.insert(code.end(), {0xe3,2, 0xb0,0x5a});
      add_transfer(std::format("count jump a{} o{}", a32 ? 32 : 16, o32 ? 32 : 16), code);
    }
    // FF00h + 3 + FDh = 10000h. Truncate before checking CS.limit.
    auto &wrap = add_transfer("jmp rel16 wraps IP", {0xe9,0xfd,0});
    wrap.ip = 0xff00;
    wrap.patches.push_back({VM_CODE, {0xcc}});
    add_transfer("jmp rel32 past CS", {0x66,0xe9,0xfa,0xfe,0,0}, 13);
    add_transfer("jmp eax past CS", {0x66,0xb8,0,0,1,0, 0x66,0xff,0xe0}, 13);
    add_transfer("jmp far past CS", {0x66,0xea,0,0,1,0,sel,high}, 13);
    add_transfer("jump taken past CS", {0x31,0xc0, 0x66,0x0f,0x84,0xf7,0xfe,0,0}, 13);
    add_transfer("jump not taken past CS", {0x31,0xc0, 0x66,0x0f,0x85,0xf7,0xfe,0,0});
    add_transfer("int1 through DPL 0 gate", {0xf1}, 1).gate_dpl = 0;
    auto &denied = add_transfer("int 1 through DPL 0 gate", {0xcd,1}, 13);
    denied.gate_dpl = 0;
    denied.error = 1 * 8 + 2;
    add_transfer("into OF clear", {0x31,0xc0, 0xce});
    add_transfer("into OF set", {0xb0,0x7f, 0x04,1, 0xce}, 4);
    if (!vm86)
      add_transfer("iret null CS", {0x68,2,0, 0x6a,0, 0x68,0,4, 0xcf}, 13);
    add_transfer("call rel32 past CS", {0x66,0xe8,0xfa,0xfe,0,0}, 13);
    add_transfer("call eax past CS", {0x66,0xb8,0,0,1,0, 0x66,0xff,0xd0}, 13);
    add_transfer("call far past CS", {0x66,0x9a,0,0,1,0,sel,high}, 13);
    add_transfer("call rel32 beyond SS", {0x66,0xe8,0,0,0,0}, 12).sp = 0x12340002;
    // SP may wrap between the two dword pushes (SP=4). A single
    // push crossing FFFFh raises #SS, on the CS slot for SP=1..3
    // and after writing CS on the EIP slot for SP=5..7.
    for (u8 sp = 0; sp <= 8; ++sp) {
      auto &t = add_transfer("call far ptr16:32 sp=" + std::to_string(sp),
                         {0x66,0x9a,8,1,0,0,sel,high}, sp % 4 == 0 ? 3 : 12);
      t.sp = 0x12340000 + sp;
    }
  }
  ts.push_back({"IRET in vm86", {0x68,0x02,0x02, 0x68,0x01,0x20, 0x68,0,4, 0xcf}});
  ts.back().patches.push_back({0x20410, {0xcc}});
  ts.push_back({"IRETD in vm86", {0x66,0x68,2,2,0,0, 0x66,0x68,1,0x20,0,0,
                                 0x66,0x68,0,4,0,0, 0x66,0xcf}});
  ts.back().patches.push_back({0x20410, {0xcc}});
  for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
      {"HLT", {0xf4}}, {"CLI", {0xfa}}, {"STI", {0xfb}},
      {"PUSHF", {0x9c}}, {"PUSHFD", {0x66,0x9c}},
      {"POPF", {0x68,2,0,0x9d}}, {"POPFD", {0x66,0x68,2,0,0,0,0x66,0x9d}},
      {"IRET", {0xcf}}, {"INT", {0xcd,0x80}}}) {
    for (unsigned iopl : {0U, 3U}) {
      Test t{name + " IOPL=" + std::to_string(iopl), code};
      t.flags = VM_FLAG | (iopl << 12) | 2;
      if (iopl != 3 || name == "HLT") t.vector = 13;
      else if (name == "INT") t.vector = 0x80;
      else if (name == "IRET") continue; // explicit valid frames above
      ts.push_back(t);
    }
  }
  for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
      {"ARPL", {0x63,0xc0}}, {"SLDT", {0x0f,0x00,0xc0}},
      {"STR", {0x0f,0x00,0xc8}}, {"LLDT", {0x0f,0x00,0xd0}},
      {"LTR", {0x0f,0x00,0xd8}}, {"VERR", {0x0f,0x00,0xe0}},
      {"VERW", {0x0f,0x00,0xe8}}, {"LAR", {0x0f,0x02,0xc0}},
      {"LSL", {0x0f,0x03,0xc0}}}) {
    Test t{name + " #UD", code}; t.vector = 6; ts.push_back(t);
  }
  // Also #UD in virtual-8086 mode in both manuals: SWAPGS outside 64-bit
  // mode (SDM Vol.2B SWAPGS 4-697; APM Vol.3 SWAPGS p.485); CLAC and STAC,
  // "not recognized in virtual-8086 mode" (SDM Vol.2A CLAC 3-139, Vol.2B
  // STAC 4-670; APM Vol.3 CLAC p.381, STAC p.477); SYSCALL and SYSRET,
  // which the SDM does not recognize in virtual-8086 mode (Vol.2B SYSCALL
  // 4-701, SYSRET 4-711) and the APM makes #UD with IA32_EFER.SCE = 0, as
  // here (Vol.3 SYSCALL p.489, SYSRET p.496).
  for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
      {"BLSI", {0xc4,0xe2,0x78,0xf3,0xd8}},
      {"VZEROUPPER", {0xc5,0xf8,0x77}},
      {"VMXON", {0xf3,0x0f,0xc7,0x36,0,1}},
      {"SWAPGS", {0x0f,0x01,0xf8}}, {"CLAC", {0x0f,0x01,0xca}},
      {"STAC", {0x0f,0x01,0xcb}}, {"SYSCALL", {0x0f,0x05}},
      {"SYSRET", {0x0f,0x07}}}) {
    Test t{name + " #UD in vm86", code}; t.vector = 6; ts.push_back(t);
  }
  // Both FRED returns are #UD with FRED disabled on Intel. AMD's CLAC
  // alias also raises #UD at CPL3 or in virtual-8086 mode.
  for (bool vm86 : {true, false}) for (u8 prefix : {0xf2, 0xf3}) {
    Test t{std::string(vm86 ? "vm86 " : "protected16 ") +
           (prefix == 0xf2 ? "ERETS" : "ERETU"), {prefix, 0x0f, 1, 0xca}};
    if (!vm86) {
      t.flags &= ~VM_FLAG;
      t.vm86_frame = false;
    }
    t.flags |= 1 << 18; // AC
    t.vector = 6;
    ts.push_back(std::move(t));
  }
  // APM Vol. 3 pp. 487–490 and 495–498. In legacy mode SCE enables
  // AMD SYSCALL and SYSRET. Intel raises #UD regardless of SCE.
  for (bool vm : {true, false}) {
    const bool amd = __builtin_cpu_is("amd");
    const u32 dispatch = HANDLERS + 0x40 * 16;
    const u32 user = VM_CODE + 0x400;
    const std::string mode = vm ? "vm86 " : "protected16 ";
    auto fast = [&](std::string name, Bytes code, unsigned vector) -> Test & {
      ts.emplace_back(mode + name, std::move(code));
      Test &t = ts.back();
      if (!vm) t.flags &= ~VM_FLAG;
      t.flags |= 0x200;
      t.vector = vector;
      t.vm86_frame = vm && (vector == 6 || vector == 13);
      return t;
    };
    for (u64 cs : {8, 9, 10, 11}) {
      // Both CPUs force RPL 0 on entry and RPL 3 on exit.
      auto &t = fast(std::format("SYSENTER cs={}", cs), {0x0f,0x34}, 0x40);
      t.sysenter_cs = cs;
      t.sysenter_eip = dispatch;
      t.sysenter_esp = 0x9f00;
      auto &x = fast(std::format("SYSENTER SYSEXIT cs={}", cs), {0x0f,0x34}, 0x80);
      x.sysenter_cs = cs;
      x.sysenter_eip = dispatch;
      x.sysenter_esp = 0x9f00;
      x.patches.push_back({dispatch, {0xb9,0,8,3,0,  // mov ecx, VM_STACK + 800h
                                      0xba,u8(user),u8(user>>8),u8(user>>16),0,
                                      0x0f,0x35}});
      x.patches.push_back({user, {0x8c,0xd3, 0xcd,0x80}});
      // HLT at STAR.EIP captures CS, SS, ECX and EFLAGS on entry.
      auto &s = fast(std::format("SYSCALL cs={}", cs), {0x0f,0x05}, amd ? 0x40 : 6);
      s.star = (cs << 32) | dispatch;
      // The 32-bit entry stub sets ECX to the user target. Read SS
      // there and use INT 80H to capture the return frame.
      auto &r = fast(std::format("SYSCALL SYSRET cs={}", cs), {0x0f,0x05}, amd ? 0x80 : 6);
      r.star = ((cs + 32) << 48) | (8ULL << 32) | dispatch;
      r.patches.push_back({dispatch, {0xb9,u8(user),u8(user>>8),u8(user>>16),0, 0x0f,0x07}});
      r.patches.push_back({user, {0x8c,0xd3, 0xcd,0x80}});
    }
    fast("SYSRET SCE", {0x0f,0x07}, amd ? 13 : 6).star = (8ULL << 32) | dispatch;
    if (!vm) fast("SWAPGS", {0x0f,0x01,0xf8}, 6);
    fast("LOCK SYSEXIT", {0xf0,0x0f,0x35}, 6);
  }
  // SYSENTER from virtual-8086 mode, which both manuals allow: "IF CR0.PE
  // = 0 OR (... IA32_SYSENTER_CS[15:2] = 0) THEN #GP(0)", then VM and IF
  // cleared, CS := IA32_SYSENTER_CS AND FFFCH and SS := CS + 8 at CPL 0,
  // ESP := IA32_SYSENTER_ESP, EIP := IA32_SYSENTER_EIP (SDM Vol.2B
  // SYSENTER 4-703); "MSR_SYSENTER_CS was a null selector" is the #GP of
  // virtual-8086 and protected mode (APM Vol.3 SYSENTER p.492).  The
  // selector's RPL, which the manuals give differently, is 0 here.  The
  // run ends at the HLT at IA32_SYSENTER_EIP.
  {
    Test t{"SYSENTER from vm86", {0x0f,0x34}};
    t.flags |= 0x200;  // IF, which SYSENTER clears
    t.sysenter_cs = 0x08;
    t.sysenter_esp = 0x9f00;
    t.sysenter_eip = HANDLERS + 0x40 * 16;
    t.vector = 0x40;
    t.vm86_frame = false;
    ts.push_back(t);
    for (u32 cs : {0U, 3U}) {
      Test f{"SYSENTER with IA32_SYSENTER_CS=" + std::to_string(cs) + " #GP", {0x0f,0x34}};
      f.sysenter_cs = cs;
      f.vector = 13;
      ts.push_back(f);
    }
  }
  // SYSEXIT in virtual-8086 mode: #GP(0) in both manuals ("The SYSEXIT
  // instruction is not recognized in virtual-8086 mode", SDM Vol.2B
  // SYSEXIT 4-708; "This instruction is only recognized in protected
  // mode", APM Vol.3 SYSEXIT p.494, a #GP).
  {
    Test t{"SYSEXIT in vm86 #GP", {0x0f,0x35}};
    t.sysenter_cs = 0x08;
    t.vector = 13;
    ts.push_back(t);
  }
  // SYSENTER to CPL 0, and SYSEXIT from there to protected mode at CPL 3:
  // CS := IA32_SYSENTER_CS + 16 and SS := CS + 8 at CPL 3, ESP := ECX, EIP
  // := EDX (SDM Vol.2B SYSEXIT 4-707; APM Vol.3 SYSEXIT p.493), where INT
  // 80H, through the DPL 3 gate, ends the run on the monitor stack.  With
  // IA32_SYSENTER_CS = 0BH the selectors are 1BH and 23H in both manuals:
  // the SDM forces the RPL to 3, the APM takes the selector's.
  {
    const u32 user_eip = VM_CODE + 0x400, user_esp = VM_STACK + 0x800;
    Test t{"SYSENTER, SYSEXIT to CPL 3, INT 80H", {0x0f,0x34}};
    t.sysenter_cs = 0x0b;
    t.sysenter_esp = 0x9f00;
    t.sysenter_eip = HANDLERS + 0x40 * 16;
    Bytes handler = {0xb9};  // mov ecx, user_esp
    for (unsigned i = 0; i < 4; i++) handler.push_back(user_esp >> (i * 8));
    handler.push_back(0xba);  // mov edx, user_eip
    for (unsigned i = 0; i < 4; i++) handler.push_back(user_eip >> (i * 8));
    handler.insert(handler.end(), {0x0f, 0x35});  // sysexit
    t.patches.push_back({HANDLERS + 0x40 * 16, handler});
    t.patches.push_back({user_eip, {0xcd, 0x80}});
    t.vector = 0x80;
    t.vm86_frame = false;
    ts.push_back(t);
  }
  for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
      {"MOV CR0", {0x0f,0x20,0xc0}}, {"CLTS", {0x0f,0x06}},
      {"LGDT", {0x0f,0x01,0x16,0,1}}, {"LIDT", {0x0f,0x01,0x1e,0,1}}}) {
    Test t{name + " #GP", code}; t.vector = 13; ts.push_back(t);
  }
  for (unsigned iopl : {0U, 3U}) {
    for (bool allow : {false, true}) {
      for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
          {"IN", {0xe4,0xe0}}, {"OUT", {0xb0,0x5a,0xe6,0xe0}},
          {"INS", {0xba,0xe0,0, 0xbf,0,2, 0xfc, 0x6d}},
          {"OUTS", {0xba,0xe0,0, 0xbe,0,1, 0xfc, 0x6f}}}) {
        Test t{name + (allow ? " allowed" : " denied") + " IOPL=" + std::to_string(iopl), code};
        t.flags = VM_FLAG | (iopl << 12) | 2;
        t.allow_io = allow;
        t.vector = allow ? 3 : 13;
        ts.push_back(t);
      }
    }
  }

  // Both entries use CS.D = 0. Load DS and ES from SS so that both
  // point at VM_STACK in protected and virtual-8086 mode.
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, const Bytes &body, unsigned vector = 3) {
      Test t{std::string(vm86 ? "vm86 " : "protected16 ") + name,
             {0x16,0x1f, 0x16,0x07}}; // push ss, pop ds, push ss, pop es
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.code.insert(t.code.end(), body.begin(), body.end());
      t.patches.push_back({VM_STACK + 0x100, {0xef,0xcd,0xab,0x89,1,2,3,4}});
      t.patches.push_back({VM_STACK + 0x200, {0xef,0xcd,0xab,0x89,0,0,0,0}});
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    for (int bits : {8, 16, 32}) {
      auto width = std::to_string(bits);
      auto emit = [&](Bytes &code, u8 byte_op, u8 other_op) {
        if (bits == 32) code.push_back(0x66);
        code.push_back(bits == 8 ? byte_op : other_op);
      };
      for (u8 prefix : {0, 0xf2, 0xf3}) {
        Bytes code{0xbe,0,1, 0xbf,u8(prefix == 0xf3 ? 0 : 4),2};
        if (prefix) code.insert(code.end(), {0xb9,7,0, prefix});
        emit(code, 0xa6, 0xa7);
        add("cmps" + width + " prefix=" + std::to_string(prefix), code);
      }
      for (bool equal : {false, true}) for (bool memory : {false, true}) {
        Bytes code{0x66,0xb8,u8(equal ? 0xef : 0xee),0xcd,0xab,0x89,
                   0x66,0xb9,0x54,0x76,0xba,0x98};
        if (memory) code.push_back(0xf0);
        else code.insert(code.end(), {0x66,0xbb,0xef,0xcd,0xab,0x89});
        if (bits == 32) code.push_back(0x66);
        code.insert(code.end(), {0x0f,u8(bits == 8 ? 0xb0 : 0xb1),u8(memory ? 0x0e : 0xcb)});
        if (memory) code.insert(code.end(), {0,1});
        add("cmpxchg" + width + (memory ? " lock memory" : " register") +
            (equal ? " equal" : " unequal"), code);
      }
      Bytes imm;
      emit(imm, 0xe4, 0xe5);
      imm.push_back(0xe0);
      add("in" + width + " imm8", imm);
      ts.back().allow_io = true;
      Bytes dx{0xba,0xe0,0};
      emit(dx, 0xec, 0xed);
      add("in" + width + " dx", dx);
      ts.back().allow_io = true;
      Bytes str{0xba,0xe0,0, 0xbf,0,2, 0xb9,3,0, 0xf3};
      emit(str, 0x6c, 0x6d);
      add("rep ins" + width, str);
      ts.back().allow_io = true;
      Bytes out{0x66,0xb8,0x78,0x56,0x34,0x12};
      emit(out, 0xe6, 0xe7);
      out.push_back(0xe0);
      add("out" + width + " imm8", out);
      ts.back().allow_io = true;
      Bytes outdx{0xba,0xe0,0, 0x66,0xb8,0x78,0x56,0x34,0x12};
      emit(outdx, 0xee, 0xef);
      add("out" + width + " dx", outdx);
      ts.back().allow_io = true;
      Bytes outs{0xba,0xe0,0, 0xbe,0,1, 0xb9,2,0, 0xf3};
      emit(outs, 0x6e, 0x6f);
      add("rep outs" + width, outs);
      ts.back().allow_io = true;
    }
    // Indexed F2 byte forms outside CMPS and SCAS repeat by CX
    // alone, even when the incoming ZF is set.
    for (u8 op : {0x6c, 0x6e, 0xa4, 0xac}) {
      Bytes code{0x66,0xb9,3,0,1,0}; // CX=3, ECX=10003h
      if (op != 0x6c) code.insert(code.end(), {0xbe,0,1});
      if (op == 0x6c || op == 0xa4) code.insert(code.end(), {0xbf,0,2});
      if (op < 0xa0) code.insert(code.end(), {0xba,0xe0,0});
      code.insert(code.end(), {0xf2, op});
      add(std::format("f2 count-only {:02x}", op), code);
      ts.back().allow_io = op < 0xa0;
    }
    add("cmpsw segment limit", {0xbe,0,1, 0xbf,0xff,0xff, 0xa7}, 13);
    for (bool equal : {false, true})
      add(equal ? "cmpxchg8b equal" : "cmpxchg8b unequal",
          {0x66,0xb8,0xef,0xcd,0xab,0x89, 0x66,0xba,1,2,3,u8(equal ? 4 : 5),
           0x66,0xbb,1,2,3,4, 0x66,0xb9,5,6,7,8, 0x0f,0xc7,0x0e,0,1});
    // The permission check precedes the count check. The word at
    // offset FFFFh would fault if a zero count accessed memory.
    for (bool input : {false, true}) for (bool allow : {false, true}) {
      add(std::string(input ? "rep insw" : "rep outsw") + " zero " + (allow ? "allowed" : "denied"),
          {0xba,0xe0,0, u8(input ? 0xbf : 0xbe),0xff,0xff, 0x31,0xc9, 0xf3,u8(input ? 0x6d : 0x6f)},
          allow ? 3 : 13);
      ts.back().flags &= ~0x3000;
      ts.back().allow_io = allow;
    }
    // E7h is permitted and E8h denied. A word spans both map bytes.
    for (bool str : {false, true}) {
      add(str ? "insw bitmap crossing" : "in ax bitmap crossing",
          {0xba,0xe7,0, 0xbf,0,2, u8(str ? 0x6d : 0xed)}, 13);
      ts.back().flags &= ~0x3000;
      ts.back().allow_io = true;
      add(str ? "outsw bitmap crossing" : "out ax bitmap crossing",
          {0xba,0xe7,0, 0xbe,0,1, u8(str ? 0x6f : 0xef)}, 13);
      ts.back().flags &= ~0x3000;
      ts.back().allow_io = true;
    }
    add("outsw ss limit denied", {0xba,0xe0,0, 0xbe,0xff,0xff, 0x36,0x6f}, 13);
    ts.back().flags &= ~0x3000;
    add("outsw ds limit", {0xba,0xe0,0, 0xbe,0xff,0xff, 0x6f}, 13);
    ts.back().allow_io = true;
    add("outsw ss limit", {0xba,0xe0,0, 0xbe,0xff,0xff, 0x36,0x6f}, 12);
    ts.back().allow_io = true;
  }

  Test pf{"user page protection", {0xa1,0,1}};
  pf.supervisor_data = true; pf.vector = 14; pf.error = 5; ts.push_back(pf);

  // A 16-bit protected-mode GDT can contain 286 TSS descriptors,
  // 16-bit call gates and task gates. The last entry starts at 30h.
  for (bool vm : {false, true}) {
    auto add = [&](std::string name, Bytes code, unsigned vector) {
      Test t{std::string(vm ? "vm86 " : "protected16 ") + name, std::move(code)};
      if (!vm) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
      }
      t.vector = vector;
      ts.push_back(std::move(t));
    };
    // The protected-mode monitor runs at CPL 3. RPL zero alone
    // cannot grant access to DPL 0 data. Readable conforming code
    // bypasses both comparisons. Use SS for a valid data segment.
    for (bool write : {false, true}) {
      const std::string op = write ? "verw" : "verr";
      u8 group = write ? 0x28 : 0x20;
      if (vm) {
        if (!write) add("verr invalid memory", {0x36,0x0f,0,0x26,0xff,0xff}, 6);
        continue;
      }
      for (bool wide : {false, true}) {
        Bytes code{0x66,0xbb,0x30,0,0xcd,0xab};  // EBX = ABCD0030h
        if (wide) code.push_back(0x66);
        code.insert(code.end(), {0x0f,0,u8(group | 0xc3)});
        std::string name = op + (wide ? " o32" : " o16");
        for (u8 access : {0x92,0xf2,0x9e}) {
          add(std::format("{} access={:x}", name, access), code, 3);
          ts.back().patches.push_back({GDT + 48, {0,0,0,0,0,access,0,0}});
        }
        for (u16 off : {0xfffe, 0xffff}) {
          Bytes mem{0x36};
          if (wide) mem.push_back(0x66);
          mem.insert(mem.end(), {0x0f,0,u8(group | 6),u8(off),u8(off >> 8)});
          add(std::format("{} ss:{:x}", name, off), mem, off == 0xfffe ? 3 : 12);
          ts.back().patches.push_back({VM_STACK + off, {0x2b, 0}});
        }
      }
    }
    // The displacement ends at byte 16. This precedes #UD in
    // virtual-8086 mode and the CPL check on LLDT at CPL 3.
    for (u8 op : {0, 2, 3}) {
      Bytes code(11, 0x36);
      code.insert(code.end(), {0x0f,op,0x16,0,1});
      add(std::format("descriptor length 0f {:02x}", op), code, 13);
    }
    for (u8 op : {2, 3}) {
      std::string name = op == 2 ? "lar" : "lsl";
      if (vm) {
        add(name + " invalid", {0x0f,op,0xc3}, 6);
        continue;
      }
      for (u8 type = 0; type < 16; type++) {
        Bytes code{0xbb,0x33,0};
        if (op == 3) code.push_back(0x66);
        code.insert(code.end(), {0x0f,op,0xc3});
        add(name + " legacy type " + std::to_string(type), code, 3);
        ts.back().patches.push_back({GDT + 48, {0x34,0x12,0,0,0,u8(0xe0 | type),0x82,0}});
      }
    }
    add("lldt privilege", {0x0f,0,0xd0}, vm ? 6 : 13);
    add("ltr privilege", {0x0f,0,0xd8}, vm ? 6 : 13);
    add("lmsw privilege", {0x0f,1,0xf0}, 13);
    add("lgdt privilege", {0x0f,1,0x16,0,1}, 13);
    add("lidt privilege", {0x0f,1,0x1e,0,1}, 13);
    add("lkgs invalid", {0xf2,0x0f,0,0xf0}, 6);
  }

  Test limit{"data segment limit", {0x67,0xa1,0,0,1,0}};
  limit.vector = 13; ts.push_back(limit);
  Test stack{"stack segment limit", {0x66,0x58}};
  stack.sp = 0xffff; stack.vector = 12; ts.push_back(stack);
  // EIP above FFFFh: "RIP = temp_RIP AND 0x0000FFFF" (APM Vol.3 IRET
  // p.409), where the SDM's "IF EIP not within CS limit THEN #GP(0)"
  // (Vol.2A IRET p.3-492) is a fault of one manual only.
  Test entry{"IRETD entry truncates EIP", {}};
  entry.ip = 0x10000; entry.vector = 3;
  entry.patches.push_back({VM_CODE, {0xcc}}); ts.push_back(entry);
  add_vm86_int_tests(ts);
  add_vme_redirect_tests(ts);
  Test trap{"INT3 ignores IOPL", {0xcc}};
  trap.flags = VM_FLAG | 2; ts.push_back(trap);
  Test dpl{"INT3 gate DPL", {0xcc}};
  dpl.gate_dpl = 0; dpl.vector = 13; dpl.error = 3 * 8 + 2; ts.push_back(dpl);
  Test base{"nonzero monitor SS base", {0x90}};
  base.kernel_stack_base = 0x10000; ts.push_back(base);
  Test resume{"monitor IRETD resumes vm86", {0x0f,0x0b, 0xbb,0x34,0x12}};
  // #UD has no error code: skip UD2 in the saved EIP, then IRETD.
  resume.patches.push_back({HANDLERS + 6 * 16, {0x83,0x04,0x24,2, 0xcf}});
  ts.push_back(resume);
  Test gate16{"16-bit interrupt gate", {0xcc}};
  gate16.gate_type = 6; ts.push_back(gate16);
  gate16.name = "16-bit gate with error code";
  gate16.code = {0xf4}; gate16.vector = 13; ts.push_back(gate16);
  Test into{"INTO at IOPL 0", {0xb8,0xff,0x7f, 0x40, 0xce}};
  into.flags = VM_FLAG | 2; into.vector = 4; ts.push_back(into);

  for (u32 iopl : {0U, 3U}) {
    for (unsigned state = 0; state < 4; state++) {
      bool vif = state & 1, vip = state & 2;
      for (auto [name, code] : std::vector<std::pair<std::string, Bytes>>{
          {"CLI", {0xfa}}, {"STI", {0xfb}},
          {"PUSHF", {0x9c,0x58}}, {"PUSHFD", {0x66,0x9c,0x66,0x58}},
          {"POPF IF=0", {0x68,2,0,0x9d}},
          {"POPF IF=1", {0x68,2,2,0x9d}},
          {"POPFD", {0x66,0x68,2,0,0,0,0x66,0x9d}},
          {"IRET", {0x68,2,0,0x68,0,0x20,0x68,0,4,0xcf}},
          {"IRET IF=1", {0x68,2,2,0x68,0,0x20,0x68,0,4,0xcf}},
          {"IRET TF=1", {0x68,2,1,0x68,0,0x20,0x68,0,4,0xcf}},
          {"IRETD", {0x66,0x68,2,0,0,0,0x66,0x68,0,0x20,0,0,
                      0x66,0x68,0,4,0,0,0x66,0xcf}}}) {
        if (iopl == 3 && name == "IRET TF=1") continue;
        Test t{"VME " + name + " IOPL=" + std::to_string(iopl) +
               " VIF=" + std::to_string(vif) + " VIP=" + std::to_string(vip), code};
        t.cr4 = 1;
        t.flags = VM_FLAG | 2 | (iopl << 12) | (vif ? VIF_FLAG : 0) |
                  (vip ? VIP_FLAG : 0);
        if ((vif && vip) ||
            (iopl == 0 && (name == "PUSHFD" || name == "POPFD" || name == "IRETD" ||
                           name == "IRET TF=1" ||
                           (vip && (name == "STI" || name == "POPF IF=1" ||
                                    name == "IRET IF=1")))))
          t.vector = 13;
        t.patches.push_back({VM_CODE + 0x400, {0xcc}});
        ts.push_back(t);
      }
      for (bool redirect : {false, true}) {
        Test t{"VME INT IOPL=" + std::to_string(iopl) +
               " state=" + std::to_string(state) + (redirect ? " redirected" : " monitored"),
               {0xcd,0x21}};
        t.flags = VM_FLAG | 2 | (iopl << 12) | (vif ? VIF_FLAG : 0) |
                  (vip ? VIP_FLAG : 0);
        t.cr4 = 1;
        if (redirect) {
          t.supervisor_ivt = true;
          t.patches.push_back({TSS + IO_MAP - 32 + 0x21 / 8, {0xfd}});
          t.patches.push_back({0x21 * 4, {0,4,0,0x20}});
          t.patches.push_back({VM_CODE + 0x400, {0xcf}});
        } else {
          t.vector = iopl == 3 ? 0x21 : 13;
        }
        if (vif && vip) t.vector = 13;
        ts.push_back(t);
      }
    }
  }
  Test tf{"VME POPF rejects TF", {0x68,2,1,0x9d}};
  tf.cr4 = 1; tf.flags = VM_FLAG | 2; tf.vector = 13; ts.push_back(tf);
  for (bool db : {false, true}) {
    Test down{"expand-down monitor stack " + std::to_string(db ? 32 : 16), {0x90}};
    down.kernel_stack_limit = 0x9000;
    down.kernel_stack_access = 0x97;
    down.kernel_stack_flags = db ? 4 : 0;
    ts.push_back(down);
  }
  for (bool down : {false, true}) {
    Test wrap{"16-bit monitor stack at zero" + std::string(down ? " expand-down" : ""), {0x90}};
    wrap.kernel_stack_limit = down ? 0x9000 : 0xffff;
    wrap.kernel_stack_access = down ? 0x97 : 0x93;
    wrap.kernel_stack_flags = 0;
    wrap.kernel_sp = 0;
    ts.push_back(wrap);
  }
  // A gate's width controls the saved ESP slot. The destination SS.B
  // controls whether the stack switch writes SP or ESP. Vary the old
  // stack width too, setting a distinct ESP after entry in all cases.
  for (bool call : {false, true}) for (bool gate32 : {false, true})
    for (bool old32 : {false, true}) for (bool new32 : {false, true}) {
      Test t{std::string("protected ") + (call ? "CALL" : "INT3") +
             (gate32 ? " gate32" : " gate16") + (old32 ? " SS32" : " SS16") +
             (new32 ? " to SS32" : " to SS16"),
             {0x66, 0x89, 0xe1,                    // mov ecx, esp
              0x66, 0xbc, 0x00, 0xff, 0xbc, 0x9a}}; // mov esp, 9abcff00h
      if (call) t.code.insert(t.code.end(), {0x9a, 0, 0, 0x33, 0});
      t.flags = 2;
      t.vm86_frame = false;
      t.gate_type = gate32 ? 0xe : 0x6;
      t.user_stack32 = old32;
      t.kernel_stack_flags = new32 ? 4 : 0;
      t.kernel_stack_limit = 0xffff;
      // Include SP=0, for which the frame starts just below 64 KiB.
      t.kernel_sp = new32 ? KERNEL_SP : (old32 ? 0x56780000 : 0x5678a000);
      ts.push_back(t);
    }
  return ts;
}

// 16-bit code segments with 16-bit addressing. VM86 permits legacy SSE but
// must reject VEX and EVEX even with the corresponding state enabled.
static void add_simd_tests(std::vector<Test> &ts, bool model_only) {
  u32 ecx1 = model_only ? ~0u : leaf(1).ecx;
  u32 ebx7 = model_only ? ~0u : leaf(7).ebx;
  u32 xstate = model_only ? ~0u : leaf(0xd).eax;
  if (!(ecx1 & bit_XSAVE)) {
    fprintf(stderr, "vm86: skipping SIMD register checks without XSAVE\n");
    return;
  }
  const bool avx = (ecx1 & bit_AVX) && (xstate & 7) == 7;
  const bool avx512 = avx && (ebx7 & bit_AVX512F) && (xstate & 0xe0) == 0xe0;
  const bool vaes = model_only || (leaf(7).ecx & bit_VAES);
  for (bool vm86 : {true, false}) {
    auto add = [&](std::string name, Bytes op, bool legacy, bool binary, bool memory,
                   Bytes setup = {0xbf, 0, 4}, u32 pos = 0x400) {
      Test t{(vm86 ? "vm86 " : "protected16 ") + name, {}};
      if (!vm86) {
        t.flags &= ~VM_FLAG;
        t.vm86_frame = false;
        t.code = {0x0e, 0x1f};  // push cs; pop ds
      }
      t.cr4 = 0x40600; // OSXSAVE, OSXMMEXCPT, OSFXSR
      t.xcr0 = avx512 ? 0xe7 : avx ? 7 : 3;
      if (vm86 && !legacy)
        t.vector = 6;
      else
        t.simd_reads = (binary ? (legacy ? 1 : 2) : 0) | (memory ? 0 : 4);
      if (memory) {
        auto source = simd_operand(2);
        t.patches.push_back({(vm86 ? 0x50000 : VM_CODE) + pos,
                             Bytes(source.begin(), source.end())});
        t.code.insert(t.code.end(), setup.begin(), setup.end()); // default mov di,0x400
      }
      t.code.insert(t.code.end(), op.begin(), op.end());
      ts.push_back(std::move(t));
    };
    // 16-bit offsets wrap before adding the segment base. FE00h
    // puts the header at offset zero. At FD80h the AVX component
    // crosses the boundary after YMM3_H. Use SS as a writable DS.
    if (avx) {
      auto xstate_image = [&](std::string name, u16 pos, u8 op, u8 digit,
                              bool addr32 = false, u8 request = 6) -> Test & {
        Test t{(vm86 ? "vm86 " : "protected16 ") + name,
               {0x16,0x1f, 0x66,0xbf,u8(pos),u8(pos >> 8),0,0,  // push ss; pop ds; mov edi,pos
                0x66,0xb8,request,0,0,0, 0x66,0x31,0xd2}};     // EDX:EAX request bitmap
        if (addr32) t.code.push_back(0x67);
        t.code.insert(t.code.end(), {0x0f,op,u8(digit * 8 + (addr32 ? 7 : 5))});
        if (!vm86) {
          t.flags &= ~VM_FLAG;
          t.vm86_frame = false;
        }
        t.cr4 = 0x40600;
        t.xcr0 = 7;
        t.simd_reads = 0xff;
        t.xmm0_bytes = 32;
        Bytes header(64);
        if (digit == 5) header[0] = 6;
        t.patches.push_back({VM_STACK + u16(pos + 512), header});
        return ts.emplace_back(std::move(t));
      };
      xstate_image("xsave [fd80h] wrap", 0xfd80, 0xae, 4);
      xstate_image("xrstor [fe00h] wrap", 0xfe00, 0xae, 5);
      // With 32-bit addressing the AVX region exceeds the segment.
      // #GP must leave the in-bounds SSE state and image untouched.
      xstate_image("xsave [edi] beyond DS", 0xfd80, 0xae, 4, true).vector = 13;
      xstate_image("xrstor [edi] beyond DS", 0xfd80, 0xae, 5, true).vector = 13;
      if (model_only || (leaf(0xd, 1).eax & 2)) {
        xstate_image("xsavec [ffc0h] wrap", 0xffc0, 0xc7, 4);
        // A compacted AVX slot can be outside the segment if only
        // SSE is requested. Initialization may still touch the slot.
        for (bool init : {false, true}) {
          auto &tc = xstate_image(init ? "xrstor compact AVX init" : "xrstor compact SSE only",
                                  0xfd80, 0xae, 5, true, init ? 6 : 2);
          auto &header = tc.patches.back().second;
          header[0] = init ? 0 : 6;
          header[8] = 6;
          header[15] = 0x80;
          if (init && !__builtin_cpu_is("amd")) tc.vector = 13;
        }
      }
    }

    // SDM pp. 5-154–179. VEXTRACT reverses the ModRM operands.
    // Give its stores a writable DS and compare the whole memory image.
    auto vector_operand = [&](std::string name, Bytes code, int bytes,
                              bool binary, bool imm, bool store = false) {
      name = "vector operands " + name;
      add(name + " reg", code, false, binary, false);
      code[code.size() - 1 - int(imm)] = store ? 0x15 : 0x05;
      for (int over : {0, 1}) {
        int pos = 0x10000 - bytes + over;
        add(name + (over ? " split" : " end"), code, false, binary, true,
            {0xbf, u8(pos), 0xff}, pos);
        auto &t = ts.back();
        if (!vm86 && store) {
          t.simd_reads = 4;
          t.code[0] = 0x16; // push ss in place of push cs
          t.patches[0].first = VM_STACK + pos;
        }
        if (!vm86 && over) t.vector = 13;
      }
    };
    if (avx) {
      vector_operand("vextractf128", {0xc4,0xe3,0x7d,0x19,0xd0,0xff}, 16, false, true, true);
      if (ebx7 & bit_AVX2)
        vector_operand("vextracti128", {0xc4,0xe3,0x7d,0x39,0xd0,0xff}, 16, false, true, true);
    }
    if (avx512) for (int ll : {0, 1, 2}) {
      if (ll != 2 && !(ebx7 & bit_AVX512VL)) continue;
      auto vl = std::format(" VL={}", 128 << ll);
      u8 p2 = 8 | (ll << 5);
      if (ebx7 & bit_AVX512BW)
        vector_operand("vdbpsadbw" + vl, {0x62,0xf3,0x75,p2,0x42,0xc2,0x1b}, 16 << ll, true, true);
      if (model_only || (leaf(7, 1).eax & (1u << 5)))
        vector_operand("vdpbf16ps" + vl, {0x62,0xf2,0x76,p2,0x52,0xc2}, 16 << ll, true, false);
      for (bool w : {false, true}) {
        u8 p1 = w ? 0xfd : 0x7d;
        vector_operand((w ? "vexpandpd" : "vexpandps") + vl,
                       {0x62,0xf2,p1,p2,0x88,0xc2}, 16 << ll, false, false);
        for (int bytes : {16, 32}) for (bool integer : {false, true}) {
          if (bytes >= (16 << ll)) continue;
          if ((bytes == 16 ? w : !w) && !(ebx7 & bit_AVX512DQ)) continue;
          u8 op = (integer ? 0x39 : 0x19) + (bytes == 32 ? 2 : 0);
          int elem = w ? 8 : 4;
          auto name = std::format("vextract{}{}x{}", integer ? 'i' : 'f', 8 * elem, bytes / elem);
          vector_operand(name + vl, {0x62,0xf3,p1,p2,op,0xd0,0xff}, bytes, false, true, true);
        }
      }
    }
    // Each VFPCLASS has one immediate byte after the source. Include
    // the last valid tuple and a tuple extending one byte past DS.limit.
    if (avx512) for (int bytes : {2, 4, 8}) {
      bool fp16 = model_only || (leaf(7).edx & bit_AVX512FP16);
      if (bytes != 2 && !(ebx7 & bit_AVX512DQ)) continue;
      for (bool scalar : {false, true}) for (int ll : {0, 1, 2}) {
        if (scalar ? ll != 0 : ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        int size = scalar ? bytes : 16 << ll;
        for (int pos : {0, 65536 - size, 65537 - size}) {
          Bytes code{0x62, 0xf3, u8(bytes == 2 ? 0x7c : bytes == 4 ? 0x7d : 0xfd),
                     u8(8 | (ll << 5)), u8(scalar ? 0x67 : 0x66), u8(pos ? 0x0d : 0xca), 0xff};
          auto name = std::format("VFPCLASS elem={} size={} pos={:#x}", bytes, size, pos);
          add(name, code, false, false, pos != 0, {0xbf, u8(pos), u8(pos >> 8)}, pos);
          auto &t = ts.back();
          t.has_avx512_fp16 = fp16;
          if (bytes == 2 && !fp16) t.vector = 6;
          else if (!vm86 && pos + size > 65536) t.vector = 13;
        }
      }
    }
    // The read/write accumulator is an input even with a memory source.
    if (avx) for (auto op : packed_dots) for (bool vex : {true, false}) {
      bool vnni = model_only || (leaf(7, 1).eax & (1u << 4));
      if (!op.vnni() && !model_only && (leaf(7, 1).edx & (1u << op.extension_bit()))) continue;
      if (!vex && (!op.vnni() || !avx512 || (!model_only && !(leaf(7).ecx & (1u << 11))))) continue;
      for (int ll = 0; ll <= (vex ? 1 : 2); ++ll) {
        if (!vex && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        for (bool mem : {false, true}) {
          u8 rm = mem ? 5 : 0xc2;
          Bytes code = vex ? Bytes{0xc4, 0xe2, u8(0x70 | (ll << 2) | op.pp), op.opcode, rm}
                           : Bytes{0x62, 0xf2, 0x75, u8(8 | (ll << 5)), op.opcode, rm};
          add(std::format("{} {}.{} {}", op.name, vex ? "VEX" : "EVEX", 128 << ll,
                          mem ? "[di]" : "reg"), code, false, true, mem);
          auto &t = ts.back();
          t.has_avx_vnni = vnni;
          if (!vm86) t.simd_reads |= 1;
          if (vex && (!op.vnni() || !vnni)) t.vector = 6;
        }
      }
    }

    if (avx) for (auto f : vex_sha_sm_forms) {
      if (!model_only && (leaf(7, 1).eax & (1u << f.feature_bit))) continue;
      auto name = std::format("absent {}.{}", f.name, f.wide ? 256 : 128);
      add(name + " reg", f.encode(0xc2), false, false, false);
      ts.back().vector = 6;
      if (f.feature_bit != 0) {
        // [DI] crosses the segment limit. Expect #UD before #GP.
        add(name + " memory", f.encode(5), false, false, true, {0xbf,0xff,0xff}, 0xffff);
        ts.back().vector = 6;
      }
    }

    // AVX_NE_CONVERT is absent from the model and both review hosts.
    // With VEX otherwise enabled, the unadvertised forms still #UD.
    if (avx && (model_only || !(leaf(7, 1).edx & (1u << 5)))) {
      for (auto op : ne_convert_forms) for (int ll : {0, 1}) {
        auto name = std::format("{} VEX.{}", op.name, 128 << ll);
        Bytes code = {0xc4, 0xe2, u8(0x78 | (ll << 2) | op.pp), op.opcode, 5};
        add(name + " mem", code, false, false, true);
        ts.back().vector = 6;
        if (op.opcode == 0x72) {
          code.back() = 0xc2;
          add(name + " reg", code, false, false, false);
          ts.back().vector = 6;
        }
      }
    }

    if (avx512 && (model_only || (leaf(7, 1).eax & (1u << 5)))) {
      for (int ll : {0, 1, 2}) for (bool pair : {false, true}) {
        if (ll != 2 && !(ebx7 & bit_AVX512VL)) continue;
        auto name = std::format("vcvtne{}ps2bf16 EVEX.{}", pair ? "2" : "", 128 << ll);
        Bytes code = {0x62, 0xf2, u8(pair ? 0x77 : 0x7e), u8((ll << 5) | 8), 0x72, 0xc2};
        add(name + " reg", code, false, pair, false);
        code.back() = 5; // [DI]
        add(name + " mem", code, false, pair, true);
        code[3] |= 0x10;
        add(name + " broadcast", code, false, pair, true);
      }
    }

    // SDM Vol. 2C pp. 5-433–455. Include VP2INTERSECT even on hosts
    // without this extension to check the required #UD.
    if (avx && (ebx7 & bit_AVX2)) {
      for (int l : {0, 1}) for (bool mem : {false, true}) {
        u8 rm = mem ? 5 : 0xc2;
        auto tag = std::format(" VEX.{} {}", 128 << l, mem ? "[di]" : "reg");
        add("vpblendd" + tag, {0xc4,0xe3,u8(0x71 | (l << 2)),2,rm,0xa5},
            false, true, mem);
        for (u8 op : {0x78, 0x79, 0x58, 0x59, 0x5a}) {
          if (op == 0x5a && (!l || !mem)) continue;
          add(std::format("vpbroadcast {:02x}", op) + tag,
              {0xc4,0xe2,u8(0x79 | (l << 2)),op,rm}, false, false, mem);
        }
      }
    }
    if (avx512) for (int ll : {0, 1, 2}) {
      if (ll != 2 && !(ebx7 & bit_AVX512VL)) continue;
      for (bool w : {false, true}) {
        u8 unary = w ? 0xfd : 0x7d, binary = w ? 0xf5 : 0x75, p = 8 | (ll << 5);
        auto label = std::format(" EVEX.{} W{}", 128 << ll, int(w));
        for (int kind : {0, 1, 2}) {
          bool mem = kind != 0;
          u8 rm = mem ? 5 : 0xc2, control = p | (kind == 2 ? 0x10 : 0);
          auto tag = label + (kind == 2 ? " broadcast" : mem ? " [di]" : " reg");
          add("vp2intersect" + tag, {0x62,0xf2,u8(binary | 2),control,0x68,rm},
              false, true, mem);
          if (!model_only && !(leaf(7).edx & (1u << 8))) {
            ts.back().has_avx512_vp2intersect = false;
            ts.back().vector = 6;
          }
          add("vpblendmdq" + tag, {0x62,0xf2,binary,control,0x64,rm}, false, true, mem);
          if (kind == 2) continue;
          if (ebx7 & bit_AVX512BW)
            add("vpblendmbw" + tag, {0x62,0xf2,binary,p,0x66,rm}, false, true, mem);
          for (u8 op : {0x78,0x79,0x58,0x59,0x5a,0x5b}) {
            if (w && op != 0x59 && op != 0x5a && op != 0x5b) continue;
            if (op >= 0x78 && !(ebx7 & bit_AVX512BW)) continue;
            if (op == 0x5a && (!mem || ll == 0)) continue;
            if (op == 0x5b && (!mem || ll != 2)) continue;
            if (((op == 0x59 && !w) || (op == 0x5a && w) || (op == 0x5b && !w)) &&
                !(ebx7 & bit_AVX512DQ)) continue;
            add(std::format("vpbroadcast {:02x}", op) + tag,
                {0x62,0xf2,unary,p,op,rm}, false, false, mem);
          }
        }
        if (ebx7 & bit_AVX512CD) {
          add("vpbroadcast mask" + label,
              {0x62,0xf2,u8(w ? 0xfe : 0x7e),p,u8(w ? 0x2a : 0x3a),0xc2},
              false, false, false);
          ts.back().simd_reads = 0;
        }
        for (u8 op : {0x7a, 0x7b, 0x7c}) {
          if (op != 0x7c && (w || !(ebx7 & bit_AVX512BW))) continue;
          // W1 on 7C still selects EDX outside 64-bit mode.
          add(std::format("vpbroadcast {:02x} edx", op) + label,
              {0x66,0xba,0x81,0xfe,0x34,0x95,0x62,0xf2,unary,p,op,0xc2},
              false, false, false);
          ts.back().simd_reads = 0;
        }
      }
    }

    // SDM Vol. 2C pp. 5-4–6, 5-9–19 and 5-26–29. The default
    // address size selects [DI] for r/m=5, even for EVEX broadcasts.
    if (avx) {
      for (u8 op : {0x18, 0x19, 0x1a}) for (int l = op == 0x18 ? 0 : 1; l <= 1; l++) {
        for (bool mem : {false, true}) {
          if (!mem && (op == 0x1a || !(ebx7 & bit_AVX2))) continue;
          auto tag = std::format("vbroadcast VEX.{} {:02x} {}", 128 << l, op, mem ? "[di]" : "reg");
          add(tag, {0xc4,0xe2,u8(0x79 | (l << 2)),op,u8(mem ? 5 : 0xc2)}, false, false, mem);
        }
      }
    }
    if (avx512) for (int ll = 0; ll <= 2; ll++) {
      if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
      u8 p = 8 | (ll << 5);
      for (bool w : {false, true}) {
        u8 unary = w ? 0xfd : 0x7d, binary = w ? 0xf5 : 0x75;
        for (bool mem : {false, true}) {
          u8 rm = mem ? 5 : 0xc2;
          auto suffix = std::format(" EVEX.{} W{} {}", 128 << ll, int(w), mem ? "[di]" : "reg");
          for (u8 op : {0x18, 0x19, 0x1a, 0x1b}) {
            if ((op == 0x18 && w) || (op != 0x18 && ll == 0)) continue;
            if ((op == 0x1b && ll != 2) || (!mem && op >= 0x1a)) continue;
            bool dq = (op == 0x19 && !w) || (op == 0x1a && w) || (op == 0x1b && !w);
            if (dq && !(ebx7 & bit_AVX512DQ)) continue;
            add(std::format("vbroadcast {:02x}", op) + suffix,
                {0x62,0xf2,unary,p,op,rm}, false, false, mem);
          }
          for (bool bcast : {false, true}) {
            if (!mem && bcast) continue;
            auto tag = suffix + (bcast ? " broadcast" : "");
            u8 control = p | (bcast ? 0x10 : 0);
            add("valign" + tag, {0x62,0xf3,binary,control,3,rm,0xff}, false, true, mem);
            add("vblendm" + tag, {0x62,0xf2,binary,control,0x65,rm}, false, true, mem);
          }
          // VCOMPRESS reverses ModR/M. DS aliases the read-only
          // code segment in protected mode. Use SS for a valid store.
          Bytes code = {0x62,0xf2,unary,p,0x8a,u8(mem ? 0x15 : 0xd0)};
          if (mem) {
            add("vcompress" + suffix + " DS", code, false, false, true);
            if (!vm86) ts.back().vector = 13;
            code.insert(code.begin(), 0x36);
          }
          add("vcompress" + suffix + (mem ? " SS" : ""), code, false, false, mem);
          if (!vm86) ts.back().simd_reads = 4;
        }
      }
    }

    if (avx512) for (auto op : permute_expand_ops) {
      u32 ecx7 = model_only ? ~0u : leaf(7).ecx;
      if (op.opcode == 0x62 && !(ecx7 & bit_AVX512VBMI2)) continue;
      if (!op.expand() && op.elem == 1 && !(ecx7 & bit_AVX512VBMI)) continue;
      if (!op.expand() && op.elem == 2 && !(ebx7 & bit_AVX512BW)) continue;
      for (int ll = (ebx7 & bit_AVX512VL) ? 0 : 2; ll <= 2; ++ll) {
        auto label = std::format("permute expand {}.{}", op.name, 128 << ll);
        u8 p1 = (op.w() << 7) | (op.expand() ? 0x7d : 0x75);
        auto emit = [&](const char *kind, bool broadcast, int pos, bool over) {
          Bytes code{0x62,0xf2,p1,u8(8 | (ll << 5) | (broadcast << 4)),op.opcode,u8(pos ? 5 : 0xc2)};
          add(label + kind, code, false, !op.expand(), pos != 0, {0xbf, u8(pos), 0xff}, pos);
          if (!vm86 && !op.expand()) ts.back().simd_reads |= 1;
          if (!vm86 && over) ts.back().vector = 13;
        };
        emit(" register", false, 0, false);
        int pos = 65536 - (16 << ll);
        emit(" memory", false, pos, false);
        emit(" over limit", false, pos + 1, true);
        if (op.broadcast()) {
          emit(" broadcast", true, 65536 - op.elem, false);
          emit(" broadcast over limit", true, 65537 - op.elem, true);
        }
      }
    }

    // A 16-bit [DI] transfer ending exactly at the segment limit,
    // then one byte beyond it. VM86 rejects both VEX and EVEX. The
    // MAP5/6 forms also give #UD without AVX-512 FP16.
    const bool fp16 = model_only || (leaf(7).edx & bit_AVX512FP16);
    // SDM pp. 5-765–776. The FP16 forms require MAP5. With that
    // feature disabled, #UD precedes a would-be segment-limit fault.
    auto check_vector_limit = [&](std::string label, Bytes code, int bytes, bool binary, bool map5) {
      size_t start = ts.size();
      add(label + " reg", code, false, binary, false);
      code.back() = (code.back() & 0x38) | 5; // [DI]
      for (int over : {0, 1}) {
        int pos = 65536 - bytes + over;
        add(label + (over ? " over" : " end"), code, false, binary, true,
            {0xbf, u8(pos), 0xff}, pos);
        if (over && !vm86) ts.back().vector = 13;
      }
      if (map5 && bytes > 2) {
        code[3] |= 0x10; // m16bcst
        add(label + " broadcast", code, false, binary, true, {0xbf, 0xfe, 0xff}, 65534);
      }
      if (map5 && !fp16) for (size_t i = start; i < ts.size(); ++i) {
        ts[i].has_avx512_fp16 = false;
        ts[i].vector = 6;
      }
    };
    if (avx512) {
      check_vector_limit("vector tail vucomish", {0x62,0xf5,0x7c,8,0x2e,0xca}, 2, true, true);
      for (u8 op : {0x51, 0x5c}) {
        auto name = std::string("vector tail ") + (op == 0x51 ? "vsqrt" : "vsub");
        check_vector_limit(name + "sh", {0x62,0xf5,0x76,8,op,0xc2}, 2, true, true);
        for (int ll = (ebx7 & bit_AVX512VL) ? 0 : 2; ll <= 2; ++ll) {
          u8 p1 = op == 0x51 ? 0x7c : 0x74;
          check_vector_limit(name + "ph." + std::to_string(128 << ll),
                   {0x62,0xf5,p1,u8(8 | (ll << 5)),op,0xc2}, 16 << ll, op == 0x5c, true);
        }
      }
    }
    if (avx) {
      for (int l : {0, 1}) {
        for (u8 op : {0x0e, 0x0f}) {
          auto name = std::format("vector tail vtest{}.{}", op == 0x0e ? "ps" : "pd", 128 << l);
          check_vector_limit(name, {0xc4,0xe2,u8(0x79 | (l << 2)),op,0xca}, 16 << l, true, false);
        }
        add(l ? "vector tail vzeroall" : "vector tail vzeroupper",
            {0xc5,u8(0xf8 | (l << 2)),0x77}, false, false, false);
        ts.back().simd_reads = 0;
      }
    }
    if (avx512) half_fma_forms([&](std::string name, u8 op, bool scalar, int ll) {
      if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) return;
      auto label = std::format("half FMA {}.{}", name, 128 << ll);
      auto emit = [&](const char *kind, bool broadcast, int pos, bool over) {
        Bytes code{0x62,0xf6,0x75,u8(8 | (ll << 5) | (broadcast << 4)),op,u8(pos ? 5 : 0xc2)};
        add(label + kind, code, false, true, pos != 0, {0xbf, u8(pos), 0xff}, pos);
        auto &t = ts.back();
        if (!vm86) t.simd_reads |= 1; // the old destination is an input
        t.has_avx512_fp16 = fp16;
        if (!fp16) t.vector = 6;
        else if (!vm86 && over) t.vector = 13;
      };
      emit(" register", false, 0, false);
      int pos = 65536 - (scalar ? 2 : 16 << ll);
      emit(" memory", false, pos, false);
      emit(" over limit", false, pos + 1, true);
      if (!scalar) {
        emit(" broadcast", true, 65534, false);
        emit(" broadcast over limit", true, 65535, true);
      }
    });
    for (const auto &o : packed_half_ops) {
      bool store = o.map == 3;
      for (bool vex : {true, false}) {
        if (vex && (o.map > 3 || !avx || !(ecx1 & bit_F16C))) continue;
        for (int ll = 0; ll <= (vex ? 1 : 2); ll++) {
          if (!vex && (!avx512 || (ll < 2 && !(ebx7 & bit_AVX512VL)))) continue;
          int bytes = o.memory_bytes(ll);
          for (int pos : {0, 65536 - bytes, 65537 - bytes}) {
            bool mem = pos != 0;
            Bytes code = vex ? Bytes{0xc4, u8(0xe0 | o.map), u8(0x79 | (ll << 2))}
                             : Bytes{0x62, u8(0xf0 | o.map), u8((o.w << 7) | 0x7c | o.pp),
                                     u8(8 | (ll << 5))};
            code.push_back(o.opcode);
            code.push_back(store ? (mem ? 0x15 : 0xd1) : (mem ? 0x0d : 0xca));
            if (store) code.push_back(0x04);
            auto name = std::format("packed half {} {}{} pos={:#x}", o.name,
                                    vex ? "VEX" : "EVEX", 128 << ll, pos);
            add(name, code, false, false, mem, {0xbf, u8(pos), u8(pos >> 8)}, pos);
            auto &t = ts.back();
            t.has_avx512_fp16 = fp16;
            if (o.map >= 5 && !fp16) t.vector = 6;
            else if (!vm86 && pos + bytes > 65536) t.vector = 13;
            if (store && !vm86) {
              t.simd_reads = 4;
              if (mem) {
                Test writable = t;
                writable.code[0] = 0x16; // push ss in place of push cs
                writable.patches[0].first = VM_STACK + pos;
                writable.name += " writable";
                t.vector = 13; // DS initially aliases read-only code
                ts.push_back(std::move(writable));
              }
            }
          }
        }
      }
    }
    // VSCALEF always takes the value from XMM1 or its wider aliases.
    // The exponent may use a full tuple, scalar or broadcast at [DI].
    if (avx512) for (int elem : {2, 4, 8}) {
      for (bool scalar : {false, true}) {
        for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
          if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
          for (bool broadcast : {false, true}) {
            if (broadcast && scalar) continue;
            int bytes = scalar || broadcast ? elem : 16 << ll;
            for (int pos : {0, 65536 - bytes, 65537 - bytes}) {
              bool mem = pos != 0;
              if (broadcast && !mem) continue;
              Bytes code{0x62, u8(elem == 2 ? 0xf6 : 0xf2), u8(elem == 8 ? 0xf5 : 0x75),
                         u8(8 | (ll << 5) | (broadcast << 4)), u8(scalar ? 0x2d : 0x2c),
                         u8(mem ? 0x05 : 0xc2)};
              auto name = std::format("vscalef{}{} {}{} pos={:#x}", scalar ? 's' : 'p',
                                      elem == 2 ? 'h' : elem == 4 ? 's' : 'd', 128 << ll,
                                      broadcast ? " broadcast" : "", pos);
              add(name, code, false, true, mem, {0xbf, u8(pos), u8(pos >> 8)}, pos);
              auto &t = ts.back();
              t.has_avx512_fp16 = fp16;
              if (elem == 2 && !fp16) t.vector = 6;
              else if (!vm86 && pos + bytes > 65536) t.vector = 13;
            }
          }
        }
      }
    }
    // VGETMANT and VREDUCE use the full memory tuple for packed inputs and
    // just the low element for scalar inputs. The latter also read
    // the upper part of XMM1 through EVEX.vvvv.
    if (avx512) for (bool reduce : {false, true}) {
      for (int elem : {2, 4, 8}) {
        if (reduce && elem != 2 && !(ebx7 & bit_AVX512DQ)) continue;
        for (bool scalar : {false, true}) {
          for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
            if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
            int bytes = scalar ? elem : 16 << ll;
            u8 p1 = (elem == 8 ? 0x80 : 0) | (scalar ? 0x74 : 0x7c) | (elem != 2);
            for (int pos : {0, 65536 - bytes, 65537 - bytes}) {
              bool mem = pos != 0;
              u8 opcode = (reduce ? 0x56 : 0x26) + scalar;
              Bytes op{0x62, 0xf3, p1, u8(8 | (ll << 5)), opcode, u8(mem ? 0x05 : 0xc2), 0xf3};
              auto name = std::format("{}{}{} {} pos={:#x}", reduce ? "vreduce" : "vgetmant",
                                      scalar ? 's' : 'p', elem == 2 ? 'h' : elem == 4 ? 's' : 'd',
                                      128 << ll, pos);
              add(name, op, false, scalar, mem, {0xbf, u8(pos), u8(pos >> 8)}, pos);
              auto &t = ts.back();
              t.has_avx512_fp16 = fp16;
              if (elem == 2 && !fp16) t.vector = 6;
              else if (!vm86 && pos + bytes > 65536) t.vector = 13;
            }
          }
        }
      }
    }
    // The EVEX integer forms read full tuples. The VEX encodings of
    // VPMADD52 require the independent AVX-IFMA bit.
    for (u8 op : {0x44, 0xb4, 0xb5}) {
      bool count = op == 0x44;
      for (bool q : {false, true}) {
        if (!q && !count) continue;
        std::string name = count ? (q ? "vplzcntq" : "vplzcntd") :
                           op == 0xb4 ? "vpmadd52luq" : "vpmadd52huq";
        for (bool vex : {false, true}) {
          if (vex && (count || !avx)) continue;
          if (!vex && (!avx512 || !(ebx7 & (count ? bit_AVX512CD : bit_AVX512IFMA)))) continue;
          for (int ll = 0; ll <= (vex ? 1 : 2); ll++) {
            if (!vex && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
            int bytes = 16 << ll;
            for (int pos : {0, 65536 - bytes, 65537 - bytes}) {
              bool mem = pos != 0;
              Bytes code = vex ? Bytes{0xc4, 0xe2, u8(0xf1 | (ll << 2))}
                               : Bytes{0x62, 0xf2, u8((q << 7) | (count ? 0x7d : 0x75)),
                                       u8(8 | (ll << 5))};
              code.insert(code.end(), {op, u8(mem ? 0x05 : 0xc2)});
              auto desc = std::format("{} {}{} pos={:#x}", name, vex ? "VEX" : "EVEX", 128 << ll, pos);
              add(desc, code, false, !count, mem, {0xbf, u8(pos), u8(pos >> 8)}, pos);
              auto &t = ts.back();
              if (!vm86 && !count) t.simd_reads |= 1; // accumulator
              if (vex && (model_only || !(leaf(7, 1).eax & (1u << 23)))) t.vector = 6;
              else if (!vm86 && pos + bytes > 65536) t.vector = 13;
            }
          }
        }
      }
    }
    // The blend mask in XMM1 selects dwords 1 and 2, or qword 0.
    // Let the last selected element end at the limit before crossing it.
    if (avx && (ebx7 & bit_AVX2)) {
      for (bool q : {false, true}) {
        for (int ll : {0, 1}) {
          int end = ll ? 32 : q ? 8 : 12;
          for (bool store : {false, true}) {
            for (int delta : {0, 1, 2}) {
              bool off = delta == 2;
              int pos = off ? 0xffff : 65536 - end + delta;
              Bytes op{0xc4, 0xe2, u8((q << 7) | 0x71 | (ll << 2)), u8(store ? 0x8e : 0x8c), 0x15};
              auto name = std::format("vpmaskmov{} {} {} {}", q ? 'q' : 'd', 128 << ll,
                                      store ? "store" : "load", off ? "off" : delta ? "over" : "last");
              add(name, op, false, true, true, {0xbf, u8(pos), u8(pos >> 8)}, pos);
              auto &t = ts.back();
              if (!vm86) {
                if (!off) t.blend_mask = 1;
                if (delta == 1) t.vector = 13;
                if (store) {
                  t.simd_reads |= 4;
                  t.code[0] = 0x16; // push ss in place of push cs
                  t.patches[0].first = VM_STACK + pos;
                }
              }
            }
          }
        }
      }
    }
    // [DI] addresses the last complete operand, then one byte beyond
    // the segment limit. A VEX prefix in VM86 takes #UD first.
    auto load = [&](std::string name, Bytes code, bool legacy, int bytes) {
      for (bool over : {false, true}) {
        int pos = 0x10000 - bytes + over;
        add(name + (over ? " over limit" : " at limit"), code, legacy, false, true,
            {0xbf, u8(pos), 0xff}, pos);
        if (bytes == 4)
          ts.back().patches.back().second = {0x84, 0x1d, 0, 0}; // ZE set, ZM clear
        if (over && (legacy || !vm86)) ts.back().vector = 13;
      }
    };
    if (avx512) {
      bool fp16 = model_only || (leaf(7).edx & (1u << 23));
      for (auto op : scalar_conversions) {
        if (op.map != 1 && !fp16 && !vm86) continue;
        // W1 on a GPR form still selects a dword outside 64-bit
        // mode. Use [DI] at the segment boundary to check its width.
        for (int w = 0; w <= int(op.gpr()); ++w) {
          u8 p1 = (op.w(w) ? 0x80 : 0) | (op.dst ? 0x74 : 0x7c) | op.pp;
          Bytes code{0x62, u8(0xf0 | op.map), p1, 8, op.opcode, 0xc2};
          auto name = std::format("scalar EVEX {} W={}", op.name, int(op.w(w)));
          add(name + " reg", code, false, op.dst, false);
          code.back() = 0x05;
          int bytes = op.src ? op.src : 4;
          for (int over : {0, 1}) {
            int pos = 0x10000 - bytes + over;
            add(name + (over ? " over limit" : " at limit"), code, false, op.dst, true,
                {0xbf, u8(pos), 0xff}, pos);
            if (over && !vm86) ts.back().vector = 13;
          }
        }
      }
    }
    load("ldmxcsr", {0x0f, 0xae, 0x15}, true, 4);
    if (ecx1 & bit_SSE3) load("lddqu", {0xf2, 0x0f, 0xf0, 5}, true, 16);
    if (avx) {
      load("vldmxcsr", {0xc5, 0xf8, 0xae, 0x15}, false, 4);
      load("vlddqu xmm", {0xc5, 0xfb, 0xf0, 5}, false, 16);
      load("vlddqu ymm", {0xc5, 0xff, 0xf0, 5}, false, 32);
    }

    // VEX and EVEX gathers require VSIB. In protected
    // mode, 67h makes EDI + vector[2] available. The two fills select
    // no elements or all elements with index -1 (DS:0400). VM86 and
    // the default 16-bit address size each independently forbid VSIB.
    for (bool evex : {false, true}) {
      for (int ll = 0; ll <= (evex ? 2 : 1); ++ll) {
        if (evex ? !avx512 || (ll < 2 && !(ebx7 & bit_AVX512VL)) : !avx || !(ebx7 & bit_AVX2))
          continue;
        for (bool fp : {false, true}) for (bool qi : {false, true}) for (bool pd : {false, true}) {
          auto name = std::format("vsib gather {}{}{} {}.{}", fp ? "VGATHER" : "VPGATHER",
                                  qi ? 'Q' : 'D', fp ? (pd ? "PD" : "PS") : (pd ? "Q" : "D"),
                                  evex ? "EVEX" : "VEX", 128 << ll);
          Bytes code = evex ? Bytes{0x62, 0xf2, u8(pd ? 0xfd : 0x7d), u8(9 | ll << 5)}
                            : Bytes{0xc4, 0xe2, u8((pd ? 0xf1 : 0x71) | ll << 2)};
          code.insert(code.end(), {u8(0x90 + 2 * fp + qi), 4, 0x17});
          add(name + " a16", code, false, false, false);
          ts.back().simd_reads = 0;
          ts.back().vector = 6;
          code.insert(code.begin(), 0x67);
          add(name + " a32", code, false, false, true, {0x66, 0xbf, 1, 4, 0, 0});
        }
      }
    }

    // SDM Vol. 2B pp. 4-72–98 and 4-108–119. Use DS:[DI] for
    // loads and SS:[DI] for stores (DS aliases the code segment).
    auto move = [&](std::string name, u8 pp, u8 op, u8 modrm, bool merge = false,
                    bool packed = false, bool w = false) {
      bool mem = (modrm & 0xc0) == 0;
      bool store = mem && modrm == 0x15;
      u8 map = op == 0x2a ? 2 : 1;
      auto emit = [&](std::string tag, Bytes code, bool legacy = false) {
        if (store) code.insert(code.begin(), 0x36);
        code.insert(code.end(), {op, modrm});
        add(tag + name + (store ? " store" : mem ? " load" : " reg"), code, legacy, merge, mem);
        if (store && (legacy || !vm86)) ts.back().simd_reads = 4;
      };
      if (map != 2 || (ecx1 & bit_SSE4_1)) {
        Bytes code;
        constexpr u8 prefix[] = {0, 0x66, 0xf3, 0xf2};
        if (pp) code.push_back(prefix[pp]);
        code.push_back(0x0f);
        if (map == 2) code.push_back(0x38);
        emit("legacy ", code, true);
      }
      u8 p = (merge ? 0x70 : 0x78) | pp;
      if (avx) {
        emit("VEX.128 ", {0xc4, u8(0xe0 | map), p});
        if (packed && (map != 2 || (ebx7 & bit_AVX2)))
          emit("VEX.256 ", {0xc4, u8(0xe0 | map), u8(p | 4)});
      }
      if (avx512 && op != 0x50) {
        for (int ll = 0; ll <= (packed ? 2 : 0); ll++) {
          if (packed && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
          emit("EVEX." + std::to_string(128 << ll) + " ",
               {0x62, u8(0xf0 | map), u8(p | 4 | (w ? 128 : 0)), u8(8 | ll << 5)});
        }
      }
    };
    move("movhlps", 0, 0x12, 0xc2, true);
    move("movlhps", 0, 0x16, 0xc2, true);
    for (bool d : {false, true}) {
      for (bool high : {false, true}) {
        std::string name = high ? (d ? "movhpd" : "movhps") : (d ? "movlpd" : "movlps");
        move(name, d, high ? 0x16 : 0x12, 5, true, false, d);
        move(name, d, high ? 0x17 : 0x13, 0x15, false, false, d);
      }
      move(d ? "movmskpd" : "movmskps", d, 0x50, 0xc2, false, true);
      move(d ? "movntpd" : "movntps", d, 0x2b, 0x15, false, true, d);
      for (bool reverse : {false, true}) {
        std::string name = d ? "movsd" : "movss";
        move(name + (reverse ? " 11" : " 10"), 2 + d, 0x10 + reverse,
             reverse ? 0xd0 : 0xc2, true, false, d);
        move(name, 2 + d, 0x10 + reverse, reverse ? 0x15 : 5, false, false, d);
      }
    }
    if (ecx1 & bit_SSE3) for (u8 rm : {0xc2, 5}) {
      move("movshdup", 2, 0x16, rm, false, true);
      move("movsldup", 2, 0x12, rm, false, true);
    }
    move("movntdqa", 1, 0x2a, 5, false, true);
    move("movntdq", 1, 0xe7, 0x15, false, true);
    add("movntq store", {0x66, 0xb8, 0x12, 0x34, 0x56, 0x78, 0x0f, 0x6e, 0xd0,
                         0x36, 0x0f, 0xe7, 0x15}, true, false, true);
    // The same opcodes run with a 16-bit [DI] address. VEX and EVEX
    // fault in VM86. Copy the MMX destination to XMM3 for comparison.
    for (auto [name, map, op, n, mmx] : packed_multiply_forms) {
      bool q = op == 0x40 && n == 8;
      if (op == 0x0B && !(ecx1 & bit_SSSE3)) continue;
      if (map == 2 && op != 0x0B && !(ecx1 & bit_SSE4_1)) continue;
      for (bool mem : {false, true}) {
        auto emit = [&](std::string form, Bytes code, bool legacy, bool mm = false) {
          code.insert(code.end(), {op, u8(mem ? 5 : 0xC2)});
          if (mm) code.insert(code.end(), {0xF3,0x0F,0xD6,0xD8});
          add(std::format("{} {} {}", name, form, mem ? "[di]" : "register"),
              code, legacy, true, mem);
          if (mm) ts.back().x87 = true;
        };
        if (!q) {
          for (bool mm : {false, true}) {
            if (mm && !mmx) continue;
            Bytes code;
            if (mm) {
              code = {0xF2,0x0F,0xD6,0xC0};
              if (!mem) code.insert(code.end(), {0xF2,0x0F,0xD6,0xD2});
            } else code.push_back(0x66);
            code.push_back(0x0F);
            if (map == 2) code.push_back(0x38);
            emit(mm ? "mm" : "xmm", code, true, mm);
          }
          if (avx) {
            emit("VEX128", {0xC4,u8(0xE0 | map),0x71}, false);
            if (ebx7 & bit_AVX2) emit("VEX256", {0xC4,u8(0xE0 | map),0x75}, false);
          }
        }
        if (!avx512 || (q && !(ebx7 & bit_AVX512DQ)) ||
            (n == 2 && !(ebx7 & bit_AVX512BW))) continue;
        for (int ll : {0, 1, 2}) {
          if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
          emit(std::format("EVEX{}", 128 << ll),
               {0x62, u8(0xF0 | map), u8(n == 8 ? 0xF5 : 0x75), u8(8 | (ll << 5))}, false);
        }
      }
    }

    shuffle_forms(ecx1 & bit_SSSE3, avx, ebx7 & bit_AVX2, avx512,
                  ebx7 & bit_AVX512VL, ebx7 & bit_AVX512BW, [&](ShuffleForm f) {
      for (bool mem : {false, true}) {
        add(f.name + (mem ? " [di]" : " reg"), f.encode(mem ? 5 : 0xc2),
            f.legacy(), !f.imm(), mem);
        if (mem && f.broadcast) {
          f.prefix[3] |= 0x10;
          add(f.name + " broadcast", f.encode(5), false, !f.imm(), true);
        }
      }
    });

    // VINSERT reads the whole source even with k1=0. The two
    // initial fills supply empty and full masks respectively.
    if (avx) for (bool integer : {false, true}) {
      u8 op = integer ? 0x38 : 0x18;
      std::string family = integer ? "vinserti" : "vinsertf";
      auto insert = [&](std::string name, Bytes prefix, int n) {
        auto code = prefix;
        code.insert(code.end(), {0xc2, 0xfe});
        add(family + name + " reg", code, false, true, false);
        code[code.size() - 2] = 5; // [di]
        for (int over : {0, 1}) {
          int pos = 0x10000 - n + over;
          add(family + name + (over ? " over limit" : " at limit"), code,
              false, true, true, {0xbf, u8(pos), 0xff}, pos);
          if (over && !vm86) ts.back().vector = 13;
        }
      };
      if (!integer || (ebx7 & bit_AVX2)) insert("128", {0xc4, 0xe3, 0x75, op}, 16);
      if (!avx512) continue;
      for (int ll : {1, 2}) for (int n : {16, 32}) for (bool w : {false, true}) {
        if (ll == 1 && (n == 32 || !(ebx7 & bit_AVX512VL))) continue;
        if (w == (n == 16) && !(ebx7 & bit_AVX512DQ)) continue;
        int elem = w ? 8 : 4;
        insert(std::format("{}x{} VL={}", elem * 8, n / elem, 128 << ll),
               {0x62, 0xf3, u8(w ? 0xf5 : 0x75), u8(9 | ll << 5), u8(op + (n == 32 ? 2 : 0))}, n);
      }
    }

    // VSIB requires a 32-bit address in 16-bit code. Store through
    // writable DS, with only the last lane touching the segment limit.
    if (avx512) for (int ll : {0, 1, 2}) {
      if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
      for (u8 op : {0xa0, 0xa1, 0xa2, 0xa3}) for (bool w : {false, true}) {
        int idx = op & 1 ? 8 : 4;
        int elem = w ? 8 : 4;
        int n = (16 << ll) / std::max(idx, elem);
        auto name = std::format("scatter {:02x} W{} VL={}", op, int(w), 128 << ll);
        Bytes code{0x62, 0xf2, u8(w ? 0xfd : 0x7d), u8(9 | ll << 5), op, 0x0c, 0x17};
        add(name + " address 16", code, false, false, false);
        ts.back().vector = 6;
        code.insert(code.begin(), 0x67); // [edi+zmm2]
        if (vm86) {
          add(name + " address 32", code, false, false, false);
          continue;
        }
        for (bool over : {false, true}) {
          Bytes setup{
            0x66,0xbf,0,4,0,0,                // mov edi,400h
            0x62,0xf1,0x7e,0x48,0x6f,0x15,   // vmovdqu32 zmm2,[di]
            0x66,0xb8,0xff,0xff,0,0,          // mov eax,0xffff
            0xc5,0xf8,0x92,0xc8,              // kmovw k1,eax
          };
          add(name + (over ? " over limit" : " at limit"), code,
              false, true, true, setup);
          auto &t = ts.back();
          t.code[0] = 0x16; // push ss to set DS
          t.patches[0].first = VM_STACK + 0x400;
          for (int i = 0; i < n; ++i) {
            int offset = i == n - 1 ? 0xfc00 - elem + int(over) : 0x400 + 8 * i;
            if (idx == 4) store<u32>(t.patches[0].second, 4 * i, offset);
            else store<u64>(t.patches[0].second, 8 * i, offset);
          }
          if (over) t.vector = 13;
        }
      }
    }

    // Keep the reciprocal inputs exact for a bitwise comparison.
    // Register 2 holds the zero or all-ones fill (a quiet NaN).
    if (avx512) for (bool root : {false, true}) for (int size : {2, 4, 8}) {
      u64 four = size == 2 ? 0x4400 : size == 4 ? 0x40800000 : 0x4010000000000000ULL;
      for (bool scalar : {false, true}) for (int ll = 0; ll <= (scalar ? 0 : 2); ++ll) {
        if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        for (int form = 0; form <= (scalar ? 1 : 2); ++form) {
          bool mem = form != 0, bcst = form == 2;
          auto name = std::format("v{}{}{}{} {} {}", root ? "rsqrt" : "rcp",
                                  size == 2 ? "" : "14", scalar ? 's' : 'p',
                                  size == 2 ? 'h' : size == 4 ? 's' : 'd', 128 << ll,
                                  bcst ? "broadcast" : mem ? "[di]" : "reg");
          Bytes code = {0x62, u8(size == 2 ? 0xf6 : 0xf2),
                        u8((size == 8 ? 0x80 : 0) | (scalar ? 0x75 : 0x7d)),
                        u8(8 | (ll << 5) | (bcst << 4)),
                        u8(0x4c + 2 * root + scalar), u8(mem ? 5 : 0xc2)};
          add(name, code, false, scalar, mem);
          auto &t = ts.back();
          t.simd_reads &= ~4;
          if (mem) {
            auto &data = t.patches.back().second;
            for (int i = 0; i < 64; i += size) {
              u64 x = (i / size) % 2 ? 0 : four;
              memcpy(&data[i], &x, size);
            }
          }
          t.has_avx512_fp16 = fp16;
          if (size == 2 && !fp16) t.vector = 6;
        }
      }
    }

    // AVX512PF hints use VSIB without suppressing the #UD for a
    // missing feature. The model-only profile enables AVX512PF.
    if (avx512) for (u8 op : {0xc6, 0xc7}) for (u8 hint : {1, 2, 5, 6}) for (bool w : {false, true}) {
      auto name = std::format("{}pf{} {:02x} W{}", hint < 5 ? "gather" : "scatter",
                              (hint - 1) & 1, op, int(w));
      Bytes code{0x67, 0x62, 0xf2, u8(w ? 0xfd : 0x7d), 0x49, op,
                 u8((hint << 3) | 4), 0x17};
      add(name, code, false, false, true, {0x66,0xbf,0,0,1,0}); // EDI beyond DS limit
      auto &t = ts.back();
      t.has_avx512pf = ebx7 & bit_AVX512PF;
      if (!t.has_avx512pf) t.vector = 6;
    }

    // Prefetch hints consume a 16-bit displacement or a 32-bit
    // address beyond the segment. Neither causes a data fault.
    for (u8 op : {0x0d, 0x18}) for (int hint = 0; hint < 8; hint++) {
      auto check = [&](std::string what, Bytes code, bool ud = false) {
        std::string tag = op == 0x0d ? "prefetchw" : "prefetchh";
        add(tag + " /" + std::to_string(hint) + " " + what, code, true, false, false);
        ts.back().simd_reads = 0;
        if (ud) ts.back().vector = 6;
      };
      u8 field = hint << 3;
      check("disp16", {0x0f, op, u8(field | 6), 0xff, 0xff});
      check("over limit", {0x67, 0x0f, op, u8(field | 5), 0, 0, 1, 0});
      check("register", {0x0f, op, u8(field | 0xc0)}, op == 0x0d && __builtin_cpu_is("amd"));
      check("lock", {0xf0, 0x0f, op, u8(field | 5)}, true);
    }

    // All SHA encodings are legacy XMM instructions. SHA256RNDS2
    // reads XMM0 even when the explicit destination is XMM1.
    if (ebx7 & bit_SHA) {
      auto sha = [&](std::string name, u8 opcode, bool imm = false) {
        for (int pos : {0, 0xfff0, 0xfff1}) {
          bool mem = pos != 0;
          Bytes code{0x0f, u8(imm ? 0x3a : 0x38), opcode, u8(mem ? 0x0d : 0xca)};
          if (imm) code.push_back(0xfd);
          add(name + (mem ? pos == 0xfff0 ? " at limit" : " over limit" : " reg"),
              code, true, false, mem, {0xbf, u8(pos), u8(pos >> 8)}, pos);
          ts.back().simd_reads |= 2 | (opcode == 0xcb ? 1 : 0);
          if (pos == 0xfff1) ts.back().vector = 13;
        }
      };
      sha("sha1msg1", 0xc9);
      sha("sha1msg2", 0xca);
      sha("sha1nexte", 0xc8);
      sha("sha1rnds4", 0xcc, true);
      sha("sha256msg1", 0xcc);
      sha("sha256msg2", 0xcd);
      sha("sha256rnds2", 0xcb);
    }

    // SHUF takes both packed inputs. For scalar SQRT, the upper XMM
    // elements come from the old destination or the vvvv operand.
    for (bool shuffle : {true, false}) for (int pp : {0, 1, 2, 3}) {
      bool scalar = pp >= 2;
      if (scalar && shuffle) continue;
      bool binary = scalar || shuffle;
      constexpr const char *suffix[] = {"ps", "pd", "ss", "sd"};
      constexpr u8 prefix[] = {0, 0x66, 0xf3, 0xf2};
      u8 v = binary ? 0xf0 : 0xf8;
      for (bool mem : {false, true}) {
        auto emit = [&](std::string form, Bytes code, bool legacy = false) {
          code.insert(code.end(), {u8(shuffle ? 0xc6 : 0x51), u8(mem ? 5 : 0xc2)});
          if (shuffle) code.push_back(0x96);
          add(std::format("{}{} {} {}", shuffle ? "shuf" : "sqrt", suffix[pp],
                          form, mem ? "[di]" : "register"), code, legacy, binary, mem);
        };
        Bytes code;
        if (pp) code.push_back(prefix[pp]);
        code.push_back(0x0f);
        emit("legacy", code, true);
        if (avx) {
          emit("VEX128", {0xc5, u8(v | pp)});
          if (!scalar) emit("VEX256", {0xc5, u8(v | 4 | pp)});
        }
        if (!avx512) continue;
        for (int ll : {0, 1, 2}) {
          if (scalar && ll) continue;
          if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
          u8 p1 = (v & 0x78) | ((pp & 1) << 7) | 4 | pp;
          emit(std::format("EVEX{}", 128 << ll), {0x62, 0xf1, p1, u8(8 | (ll << 5))});
        }
      }
    }

    // The AMD host implements AVX-512 without FP16. Its protected-mode
    // results should be #UD even though the vector state is enabled.
    if (avx512) {
      struct Op { const char *name; u8 map, p1, op; bool scalar; };
      const Op ops[] = {
        {"vaddph", 5, 0x74, 0x58, false}, {"vaddsh", 5, 0x76, 0x58, true},
        {"vmaxph", 5, 0x74, 0x5f, false}, {"vmaxsh", 5, 0x76, 0x5f, true},
        {"vminph", 5, 0x74, 0x5d, false}, {"vminsh", 5, 0x76, 0x5d, true},
        {"vmulph", 5, 0x74, 0x59, false}, {"vmulsh", 5, 0x76, 0x59, true},
        {"vcmpph", 3, 0x74, 0xc2, false}, {"vcmpsh", 3, 0x76, 0xc2, true},
        {"vcomish", 5, 0x7c, 0x2f, true},
        {"vdivph", 5, 0x74, 0x5e, false}, {"vdivsh", 5, 0x76, 0x5e, true},
        {"vfcmaddcph", 6, 0x77, 0x56, false}, {"vfmaddcph", 6, 0x76, 0x56, false},
        {"vfcmaddcsh", 6, 0x77, 0x57, true}, {"vfmaddcsh", 6, 0x76, 0x57, true},
        {"vfcmulcph", 6, 0x77, 0xd6, false}, {"vfmulcph", 6, 0x76, 0xd6, false},
        {"vfcmulcsh", 6, 0x77, 0xd7, true}, {"vfmulcsh", 6, 0x76, 0xd7, true},
      };
      for (auto [name, map, p1, op, scalar] : ops) for (int ll : {0, 1, 2}) {
        if (ll && scalar) continue;
        if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        for (bool mem : {false, true}) {
          u8 reg = op == 0x2f ? 1 : 0;
          Bytes code = {0x62, u8(0xf0 | map), p1, u8(8 | (ll << 5)), op,
                        u8((reg << 3) | (mem ? 5 : 0xc2))};
          if (op == 0xc2) code.push_back(0x11); // LT_OQ
          add(std::format("{} {} {}", name, 128 << ll, mem ? "[di]" : "reg"),
              code, false, true, mem);
          ts.back().has_avx512_fp16 = fp16;
          if (!fp16) ts.back().vector = 6;
        }
      }
      // VMOVSH has two register encodings. VMOVW ignores W. Select
      // xmm2 as the low source on stores, and DI for the memory forms.
      for (bool word : {false, true}) for (bool store : {false, true}) {
        for (int w = 0; w <= word; w++) for (int pos : {0, 0xFFFE, 0xFFFF}) {
          bool mem = pos != 0;
          u8 p1 = word ? u8(0x7D | (w << 7)) : mem ? 0x7E : 0x76;
          u8 op = word ? (store ? 0x7E : 0x6E) : (store ? 0x11 : 0x10);
          u8 rm = store ? (mem ? 0x15 : 0xD0) : (mem ? 0x05 : 0xC2);
          Bytes code{0x62, 0xF5, p1, 8, op, rm};
          auto name = std::format("{} {:02x} W={} pos={:x}", word ? "vmovw" : "vmovsh", op, w, pos);
          add(name, code, false, !word && !mem, mem, {0xBF, u8(pos), u8(pos >> 8)}, pos);
          auto &t = ts.back();
          t.has_avx512_fp16 = fp16;
          if (!fp16) t.vector = 6;
          else if (!vm86 && pos == 0xFFFF) t.vector = 13;
          if (word && !store) t.simd_reads = 0; // EDX or m16 only
          if (!vm86 && store && mem) {
            t.simd_reads = 4;
            t.code[0] = 0x16; // push ss; pop ds for writable memory
            t.patches[0].first = VM_STACK + pos;
          }
        }
      }
    }

    // Alternating FMA reads the old destination as well as vvvv and r/m.
    for (u8 op : {0x96, 0x97, 0xa6, 0xa7, 0xb6, 0xb7}) for (bool pd : {false, true}) {
      int order = op < 0xa0 ? 132 : op < 0xb0 ? 213 : 231;
      for (bool vex : {true, false}) for (int ll = 0; ll <= (vex ? 1 : 2); ++ll) {
        if (vex && (!avx || !(ecx1 & bit_FMA))) continue;
        if (!vex && (!avx512 || (ll < 2 && !(ebx7 & bit_AVX512VL)))) continue;
        for (bool mem : {false, true}) {
          u8 rm = mem ? 5 : 0xc2;
          Bytes code = vex ? Bytes{0xc4, 0xe2, u8((pd ? 0xf1 : 0x71) | (ll << 2)), op, rm}
                           : Bytes{0x62, 0xf2, u8(pd ? 0xf5 : 0x75), u8(8 | (ll << 5)), op, rm};
          add(std::format("vfm{}{}{} {}.{} {}", op & 1 ? "subadd" : "addsub",
                          order, pd ? "pd" : "ps", vex ? "VEX" : "EVEX",
                          128 << ll, mem ? "[di]" : "reg"), code, false, true, mem);
          if (!vm86) ts.back().simd_reads |= 1;
        }
      }
    }

    // GETEXP and RNDSCALE read one element for the scalar and broadcast
    // forms. Exercise each width at and just past the segment limit.
    if (avx512) for (int elem : {2, 4, 8}) for (bool scalar : {false, true}) {
      for (bool round : {false, true}) for (int ll = 0; ll < 3; ll++) {
        if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        auto label = std::format("{}{}{} LL={}", round ? "VRNDSCALE" : "VGETEXP", scalar ? "S" : "P",
                                 elem == 2 ? "H" : elem == 4 ? "S" : "D", ll);
        int map = round ? 3 : (elem == 2 ? 6 : 2);
        int pp = round && elem == 2 ? 0 : 1;
        int op = round ? (scalar ? 10 : 8) + (elem == 8) : (scalar ? 0x43 : 0x42);
        Bytes code{0x62, u8(0xf0 | map), u8((elem == 8 ? 0x80 : 0) | (scalar ? 0x74 : 0x7c) | pp),
                   u8(8 | (ll << 5)), u8(op), 0xc2};
        if (round) code.push_back(0x22);
        auto start = ts.size();
        add(label + " reg", code, false, scalar, false);
        if (!scalar) {
          auto reserved = code;
          reserved[3] &= ~8;
          add(label + " reserved V'", reserved, false, false, false);
          if (!__builtin_cpu_is("amd")) ts.back().vector = 6;
        }
        code[5] = 5;
        for (bool broadcast : {false, true}) {
          if (broadcast && scalar) continue;
          if (broadcast) code[3] |= 0x10;
          int bytes = broadcast || scalar ? elem : 16 << ll;
          for (int over : {0, 1}) {
            int pos = 65536 - bytes + over;
            add(label + (broadcast ? " broadcast" : " memory") + (over ? " over" : " fits"),
                code, false, scalar, true, {0xbf,u8(pos),0xff}, pos);
            if (over && !vm86) ts.back().vector = 13;
          }
        }
        if (elem == 2 && !fp16) for (size_t i = start; i < ts.size(); i++) {
          ts[i].has_avx512_fp16 = false;
          ts[i].vector = 6;
        }
      }
    }

    if (avx512) for (int ll = 0; ll < 3; ll++) {
      if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
      for (auto op : vpmov_masks) {
        if (!(ebx7 & (op.bytes <= 2 ? bit_AVX512BW : bit_AVX512DQ))) continue;
        Bytes code{0x62,0xf2,u8(op.w() ? 0xfe : 0x7e),u8(8 | (ll << 5)),op.opcode,0xca};
        add(std::format("{} {}", op.name, 128 << ll), code, false, false, false);
        if (!op.to_mask()) ts.back().simd_reads = 0;
      }
      for (auto op : vpmov_narrow) {
        if (op.src == 2 && !(ebx7 & bit_AVX512BW)) continue;
        auto name = std::format("{} {} ", op.name, 128 << ll);
        Bytes code{0x62,0xf2,0x7e,u8(8 | (ll << 5)),op.opcode,0xc8};
        add(name + "reg", code, false, true, false);
        // ModR/M.reg is the source. Store to writable DS=SS at
        // the last fitting offset and then one byte past it.
        int bytes = op.lanes(ll) * op.dst;
        code.back() = 0x0d;
        for (int over : {0, 1}) {
          int pos = 65536 - bytes + over;
          add(name + (over ? "over limit" : "at limit"), code, false, true, true,
              {0x16,0x1f, 0xbf,u8(pos),0xff}, pos);
          auto &t = ts.back();
          t.patches = {{VM_STACK + pos - 1, Bytes(bytes + 2, 0x5a)}};
          if (over && !vm86) t.vector = 13;
        }
      }
    }

    // All three fences ignore ModRM.r/m, including in 16-bit code.
    for (int modrm = 0xe8; modrm <= 0xff; modrm++) {
      add("fence modrm=" + std::to_string(modrm), {0x0f, 0xae, u8(modrm)}, true, false, false);
      ts.back().simd_reads = 0;
    }
    add("loadiwkey KL disabled", {0xf3, 0x0f, 0x38, 0xdc, 0xca}, true, false, false);
    ts.back().simd_reads = 0;
    ts.back().vector = 6;

    // VFIXUPIMM and VRANGE use a scalar r/m operand for SD and SS
    // even when LL is nonzero. Test that width at the DS limit.
    if (avx512) for (u8 op : {0x50, 0x51, 0x54, 0x55}) for (bool w : {false, true}) {
      bool range = op < 0x54, scalar = op & 1;
      if (range && !(ebx7 & bit_AVX512DQ)) continue;
      int bytes = w ? 8 : 4;
      for (int ll = 0; ll <= (scalar ? 3 : 2); ++ll) {
        if (!scalar && ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        auto name = std::format("{}{}{} LL={}", range ? "vrange" : "vfixupimm",
                                scalar ? 's' : 'p', w ? 'd' : 's', ll);
        Bytes code{0x62,0xf3,u8(w ? 0xf5 : 0x75),u8(8 | (ll << 5)),op,0xc2,
                   u8(range ? 6 : 0xff)};
        add(name + " reg", code, false, true, false);
        if (ll == 3) ts.back().vector = 6;
        code[5] = 5; // [di]
        for (bool broadcast : {false, true}) {
          if (scalar && broadcast) continue;
          if (broadcast) code[3] |= 0x10;
          int size = scalar || broadcast ? bytes : 16 << ll;
          for (bool over : {false, true}) {
            int pos = 0x10000 - size + over;
            add(name + (broadcast ? " broadcast" : " memory") + (over ? " over limit" : " at limit"),
                code, false, true, true, {0xbf,u8(pos),0xff}, pos);
            if (ll == 3) ts.back().vector = 6;
            else if (over && !vm86) ts.back().vector = 13;
          }
        }
      }
    }
    if (avx512) for (u8 op : {0x23, 0x43}) for (bool w : {false, true})
      for (int ll = ebx7 & bit_AVX512VL ? 1 : 2; ll <= 2; ++ll) {
        auto name = std::format("block VSHUF{}{}.{}", op == 0x23 ? 'F' : 'I',
                                w ? "64X2" : "32X4", 128 << ll);
        Bytes code = {0x62,0xf3,u8(w ? 0xf5 : 0x75),u8(8 | (ll << 5)),op,0xc2,0x1b};
        add(name + " reg", code, false, true, false);
        code[5] = 5; // [DI]
        for (bool b : {false, true}) {
          if (b) code[3] |= 0x10;
          int size = b ? (w ? 8 : 4) : 16 << ll;
          for (bool over : {false, true}) {
            int pos = 0x10000 - size + over;
            add(name + (b ? " broadcast" : " memory") + (over ? " over limit" : " at limit"),
                code, false, true, true, {0xbf,u8(pos),0xff}, pos);
            if (over && !vm86) ts.back().vector = 13;
          }
        }
      }

    fma3_forms(avx && (ecx1 & bit_FMA), avx512, ebx7 & bit_AVX512VL, [&](Fma3Form f) {
      // Destination = register 0, vvvv = register 1, r/m = register 2 or [DI].
      u8 p = f.w ? 0xf1 : 0x71;
      Bytes code = f.evex ? Bytes{0x62,0xf2,u8(p | 4),u8(8 | (f.ll << 5)),f.opcode,0xc2}
                          : Bytes{0xc4,0xe2,u8(p | (f.ll << 2)),f.opcode,0xc2};
      std::string tag = "FMA3 " + f.name;
      add(tag + " reg", code, false, true, false);
      if (!vm86) ts.back().simd_reads |= 1;
      code.back() = 5;
      for (bool b : {false, true}) {
        if (b && (!f.evex || f.scalar)) continue;
        if (b) code[3] |= 0x10;
        for (bool over : {false, true}) {
          int pos = 0x10000 - (b ? f.elem() : f.bytes()) + over;
          add(tag + (b ? " broadcast" : " memory") + (over ? " over limit" : " at limit"),
              code, false, true, true, {0xbf,u8(pos),0xff}, pos);
          if (!vm86) {
            ts.back().simd_reads |= 1;
            if (over) ts.back().vector = 13;
          }
        }
      }
    });

    // VL names the wider operand. Even with CS.D=0, an EVEX.128
    // widening conversion takes two singles from the last eight bytes.
    if (avx512) for (auto op : packed_conversions) {
      if (op.needs_dq() && !(ebx7 & bit_AVX512DQ)) continue;
      bool unavailable = op.map() == 5 && !model_only && !(leaf(7).edx & bit_AVX512FP16);
      for (int ll = (ebx7 & bit_AVX512VL) ? 0 : 2; ll <= 2; ++ll) {
        std::string name = std::format("conversion {}.{}", op.name, 128 << ll);
        size_t start = ts.size();
        Bytes code{0x62,u8(0xf0 | op.map()),u8((op.src == 8 ? 0xfc : 0x7c) | op.pp),
                   u8(8 | (ll << 5)), op.opcode, 0xc2};
        add(name + " reg", code, false, false, false);
        code.back() = 5; // [di]
        for (bool broadcast : {false, true}) {
          if (broadcast) code[3] |= 0x10;
          int bytes = op.src * (broadcast ? 1 : op.lanes(ll));
          for (bool over : {false, true}) {
            int pos = 0x10000 - bytes + over;
            add(name + (broadcast ? " broadcast" : " memory") + (over ? " over limit" : " at limit"),
                code, false, false, true, {0xbf,u8(pos),0xff}, pos);
            if (over && !vm86) ts.back().vector = 13;
          }
        }
        // An unavailable FP16 conversion takes #UD before a segment fault.
        if (unavailable) for (size_t i = start; i < ts.size(); ++i) {
          ts[i].has_avx512_fp16 = false;
          ts[i].vector = 6;
        }
      }
    }

    permute_forms(avx, avx && (ebx7 & bit_AVX2), avx512, ebx7 & bit_AVX512VL,
                  ebx7 & bit_AVX512BW, model_only || (leaf(7).ecx & bit_AVX512VBMI),
                  [&](PermuteForm f) {
      u8 map = f.imm ? 3 : 2;
      u8 p = (f.w ? 0x80 : 0) | (f.has_v() ? 0x71 : 0x79);
      Bytes code = f.evex ? Bytes{0x62,u8(0xf0 | map),u8(p | 4),u8(8 | (f.ll << 5)),f.opcode,0xc2}
                          : Bytes{0xc4,u8(0xe0 | map),u8(p | (f.ll << 2)),f.opcode,0xc2};
      if (f.imm) code.push_back(0x39);
      std::string tag = "permute " + f.name;
      add(tag + " reg", code, false, f.has_v(), false);
      code[code.size() - 1 - f.imm] = 5; // [DI]
      for (bool b : {false, true}) {
        if (b && !f.broadcast()) continue;
        if (b) code[3] |= 0x10;
        for (bool over : {false, true}) {
          int pos = 0x10000 - (b ? f.elem : 16 << f.ll) + over;
          add(tag + (b ? " broadcast" : " memory") + (over ? " over limit" : " at limit"),
              code, false, f.has_v(), true, {0xbf,u8(pos),0xff}, pos);
          if (over && !vm86) ts.back().vector = 13;
        }
      }
    });
    if (avx512) for (auto op : evex_bitops) {
      u32 required = op.multishift() ? bit_AVX512VBMI :
                     op.popcnt() ? (op.bits < 32 ? bit_AVX512BITALG : bit_AVX512VPOPCNTDQ) :
                     op.double_shift() ? bit_AVX512VBMI2 : 0;
      if (required && !model_only && !(leaf(7).ecx & required)) continue;
      for (int ll : {0, 1, 2}) {
        if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        int width = 16 << ll;
        auto label = std::format("EVEX bits {} {}", op.name, width * 8);
        bool has_src1 = op.vvvv_source();
        add(label + " register", op.encode(ll, 7), false, has_src1, false);
        if (vm86) continue;
        for (int pos : {65536 - width, 65537 - width}) {
          add(std::format("{} DI={:#x}", label, pos), op.encode(ll, 7, 5), false,
              has_src1, true, {0xbf, u8(pos), u8(pos >> 8)}, pos);
          if (pos + width > 65536) ts.back().vector = 13;
        }
      }
    }
    packed_bit_forms(avx && (ebx7 & bit_AVX2), avx512, ebx7 & bit_AVX512VL,
                     ebx7 & bit_AVX512BW, model_only || (leaf(7).ecx & bit_AVX512BITALG),
        [&](const PackedBitForm &f) {
      for (int kind : {0, 1, 2}) {
        if (kind == 2 && !f.broadcast()) continue;
        auto code = f.encode(kind ? 5 : -1);
        if (kind == 2) code[3] |= 0x10;
        auto label = kind == 2 ? " broadcast" : kind ? " [di]" : " register";
        add("packed bit " + f.name + label, code, false, true, kind != 0);
        if (!vm86 && f.ternary()) ts.back().simd_reads |= 1;
      }
    });

    packed_shift_forms(avx, avx && (ebx7 & bit_AVX2), avx512,
                       ebx7 & bit_AVX512VL, ebx7 & bit_AVX512BW,
        [&](PackedShiftForm f) {
      for (bool mem : {false, true}) {
        if (mem && !f.memory()) continue;
        for (bool b : {false, true}) {
          if (b && (!mem || !f.broadcast())) continue;
          Bytes code;
          if (f.mmx()) {
            code = {0x0f, 0x6f, 0x4d, 16}; // movq mm1,[di+16]
            if (!f.immediate() && !mem)
              code.insert(code.end(), {0x0f, 0x6f, 0x15}); // movq mm2,[di]
          } else if (!f.immediate() && !mem && (!vm86 || f.legacy())) {
            // mov eax,3; movd xmm2,eax
            code = {0x66, 0xb8, 3, 0, 0, 0, 0x66, 0x0f, 0x6e, 0xd0};
          }
          auto op = f.encode(3, mem ? 5 : -1);
          if (b) op[3] |= 0x10;
          code.insert(code.end(), op.begin(), op.end());
          add("shift " + f.name + (b ? " broadcast" : mem ? " [di]" : " register"),
              code, f.legacy(), false, mem || f.mmx());
          auto &test = ts.back();
          test.x87 = f.mmx();
          test.simd_reads = (!vm86 || f.legacy()) && !f.mmx() && !(mem && f.immediate()) ? 2 : 0;
          if (!f.immediate() && (mem || f.mmx())) {
            auto &data = test.patches[0].second;
            store<u64>(data, 0, 3); // high count qword stays nonzero
          }
        }
      }
    });

    // Protected-mode DS aliases readable code. Exercise both its #GP on
    // stores and successful writes to the data segment via SS.
    auto check_store = [&](u32 pos = 0x400) {
      if (vm86) return;
      Test writable = ts.back();
      ts.back().vector = 13;
      writable.name += " writable";
      writable.code[0] = 0x16; // push ss in place of push cs
      writable.patches[0].first = VM_STACK + pos;
      ts.push_back(std::move(writable));
    };
    // The sign bits of the blend mask enable dwords 1,2,4,7
    // or qwords 0,3. Disabled elements may cross the DS limit.
    if (avx) for (u8 op : {0x2c, 0x2d, 0x2e, 0x2f}) for (bool wide : {false, true}) {
      auto name = std::format("vmaskmovp{} {} VL={}", op & 1 ? "d" : "s",
                              op < 0x2e ? "load" : "store", wide ? 256 : 128);
      int used = wide ? 32 : (op & 1) ? 8 : 12;
      for (int left : {used, used - 1, 1}) {
        int pos = 0x10000 - left;
        add(name + std::format(" left={}", left),
            {0xc4, 0xe2, u8(wide ? 0x75 : 0x71), op, 5}, false, true, true,
            {0xbf, u8(pos), 0xff}, pos);
        if (vm86) continue;
        auto &t = ts.back();
        if (op >= 0x2e) t.simd_reads |= 1; // store XMM0 or YMM0
        if (wide) t.xmm0_bytes = 32;
        if (left != 1) t.blend_mask = 1; // otherwise all elements are positive
        if (left == used - 1) t.vector = 13;
        if (op >= 0x2e && left != 1) check_store(pos);
      }
    }

    vector_move_forms(avx, avx512, ebx7 & bit_AVX512VL, ebx7 & bit_AVX512BW,
                      ecx1 & bit_SSE3,
        [&](VectorMove m, std::string name, Bytes prefix, bool store, int ll, bool w) {
      bool legacy = prefix.front() != 0xc4 && prefix.front() != 0x62;
      if (m.gpr() && w && legacy) return; // no REX
      for (bool mem : {false, true}) {
        // Loads into register 0. Stores read vector register 1.
        Bytes code;
        if (m.gpr() && !store && !mem)
          code = {0x66, 0xba, 0x78, 0x56, 0x34, 0x12}; // mov edx,0x12345678
        code.insert(code.end(), prefix.begin(), prefix.end());
        code.push_back((store ? 8 : 0) | (mem ? 5 : 0xc2));
        add("vector " + name + (mem ? " [di]" : " register"), code, legacy, false, mem);
        if (!vm86 || legacy)
          ts.back().simd_reads = store ? 2 : (mem || m.gpr() ? 0 : 4);
        if (store && mem) check_store();
      }
      if (m.ddup() && !ll && (!vm86 || legacy)) {
        prefix.push_back(5);
        // m64 at the segment limit. Reading a whole XMM would #GP.
        add("vector " + name + " final qword", prefix, legacy, false, true,
            {0xbf, 0xf8, 0xff}, 0xfff8);
      }
    });
    // FLDPI gives MM7 a nonzero physical value with TOP=7. Read MMX
    // destinations back into XMM3 after the transfer.
    for (u8 opcode : {0x6e, 0x6f, 0x7e, 0x7f}) {
      for (bool mem : {false, true}) {
        bool store = opcode & 0x10;
        Bytes code = {0xd9, 0xeb};
        if (opcode == 0x6e && !mem)
          code.insert(code.end(), {0x66, 0xba, 0x78, 0x56, 0x34, 0x12});
        code.insert(code.end(), {0x0f, opcode, u8((store ? 0x38 : 0) |
            (mem ? 5 : opcode == 0x6f ? 0xc7 : 0xc2))});
        if (!store || (opcode == 0x7f && !mem))
          code.insert(code.end(), {0xf3, 0x0f, 0xd6, u8(store ? 0xda : 0xd8)});
        add(std::format("vector MMX {:02x} {}", opcode, mem ? "[di]" : "register"),
            code, true, false, mem);
        ts.back().simd_reads = 0;
        ts.back().x87 = true;
        if (store && mem) check_store();
      }
    }
    for (u8 opcode : {0xe7, 0xf7}) {
      add(opcode == 0xe7 ? "vector movntq" : "vector maskmovq",
          {0xd9, 0xeb, 0x0f, opcode, u8(opcode == 0xe7 ? 0x3d : 0xff)},
          true, false, true);
      ts.back().x87 = true;
      check_store();
    }
    add("vector movdq2q", {0xd9,0xeb, 0xf2,0x0f,0xd6,0xc2, 0xf3,0x0f,0xd6,0xd8},
        true, false, false);
    ts.back().x87 = true;
    add("vector movq2dq", {0xd9,0xeb, 0xf3,0x0f,0xd6,0xc7}, true, false, false);
    ts.back().simd_reads = 0;
    ts.back().x87 = true;

    packed_arithmetic_forms(ecx1 & bit_SSSE3, ecx1 & bit_SSE4_1, avx, ebx7 & bit_AVX2,
                            avx512, ebx7 & bit_AVX512VL, ebx7 & bit_AVX512BW, ebx7 & bit_AVX512DQ,
                            [&](PackedArithmetic op, std::string tag, Bytes prefix, int bytes) {
      bool legacy = prefix[0] == 0x66 || prefix[0] == 0x0f;
      for (bool mem : {false, true}) {
        Bytes code;
        if (bytes == 8) {
          // MM0 from [di+8], MM2 from [di]. Compare physical x87 registers and tags.
          code = {0x0f,0x6f,0x45,8};
          if (!mem) code.insert(code.end(), {0x0f,0x6f,0x15});
        }
        code.insert(code.end(), prefix.begin(), prefix.end());
        code.push_back(mem ? 5 : 0xc2);
        add(tag + (mem ? " [di]" : " reg"), code, legacy, !op.absolute(), mem || bytes == 8);
        if (bytes == 8) {
          ts.back().x87 = true;
          ts.back().simd_reads = 0;
        }
      }
      if (!op.unpack() && !op.pxor()) return;
      if (bytes == 8) {
        // Read from the last four or eight bytes of DS with TOP=7.
        int size = op.opcode <= 0x62 ? 4 : 8;
        for (bool over : {false, true}) {
          int pos = 0x10000 - size + over;
          add(tag + (over ? " over limit" : " at limit"),
              {0xd9,0xeb, 0x0f,op.opcode,0x3d}, true, false, true,
              {0xbf, u8(pos), 0xff}, pos);
          ts.back().x87 = true;
          if (over) ts.back().vector = 13;
        }
      }
      if (prefix[0] == 0x62 && op.element >= 4) {
        prefix[3] |= 0x10;
        prefix.push_back(5);
        add(tag + " broadcast", prefix, false, true, true);
      }
    });
    // VPTEST reads the first operand from ModRM.reg and reserves vvvv.
    for (bool mem : {false, true}) {
      auto ptest = [&](std::string name, Bytes code, bool legacy) {
        code.push_back(mem ? 5 : 0xc2);
        add(name + (mem ? " [di]" : " reg"), code, legacy, false, mem);
        if (legacy || !vm86) ts.back().simd_reads |= 1;
      };
      if (ecx1 & bit_SSE4_1) ptest("ptest", {0x66,0x0f,0x38,0x17}, true);
      if (avx) {
        ptest("vptest xmm", {0xc4,0xe2,0x79,0x17}, false);
        ptest("vptest ymm", {0xc4,0xe2,0xfd,0x17}, false);
      }
    }
    // Packed integer operations with a register or a 16-bit [DI]
    // address. WIG is set to one. VM86 rejects VEX and EVEX.
    for (bool mem : {false, true}) {
      auto packed = [&](std::string name, Bytes op, bool legacy, int imm = -1,
                        int mask = -1) {
        // PBLENDVB uses XMM0 implicitly. Keep XMM1 as its data input.
        u8 dst = mask == 0 ? 8 : 0;
        op.push_back(u8(dst | (mem ? 5 : 0xc2)));
        if (imm >= 0) op.push_back(imm);
        add(name + (mem ? " [di]" : " reg"), op, legacy, true, mem);
        if (mask >= 0 && (legacy || !vm86)) {
          ts.back().blend_mask = mask;
          ts.back().simd_reads = 2 | (mem ? 0 : 4);
        }
      };
      const bool vpclmul = model_only || (leaf(7).ecx & bit_VPCLMULQDQ);
      for (u8 op : {0xdb,0xdf,0xe0,0xe3,0x0f,0x44}) {
        bool map3 = op == 0x0f || op == 0x44;
        bool mul = op == 0x44;
        u8 map = map3 ? 3 : 1;
        const char *name = op == 0xdb ? "pand" : op == 0xdf ? "pandn" :
                           op == 0xe0 ? "pavgb" : op == 0xe3 ? "pavgw" :
                           mul ? "pclmulqdq" : "palignr";
        int imm = mul ? 0xfe : map3 ? 13 : -1;
        if (!map3 || (ecx1 & (mul ? bit_PCLMUL : bit_SSSE3))) {
          Bytes code{0x66,0x0f};
          if (map3) code.push_back(0x3a);
          code.push_back(op);
          packed(std::string("legacy ") + name, code, true, imm);
          if (!mul) {
            // Start with two distinct qwords from the data block.
            Bytes mm{0x0f,0x6f,0x45,8, 0x0f,0x6f,0x15, 0x0f};
            if (map3) mm.push_back(0x3a);
            mm.insert(mm.end(), {op, u8(mem ? 5 : 0xc2)});
            if (map3) mm.push_back(5);
            mm.insert(mm.end(), {0xf3,0x0f,0xd6,0xd8}); // movq2dq xmm3,mm0
            add(std::string("mmx ") + name + (mem ? " [di]" : " reg"),
                mm, true, false, true);
          }
        }
        for (int ll = 0; ll < 3; ll++) {
          auto bits = std::to_string(128 << ll);
          bool vex = mul ? (ll ? vpclmul : (ecx1 & bit_PCLMUL)) : (!ll || (ebx7 & bit_AVX2));
          if (avx && ll < 2 && vex)
            packed("VEX." + bits + " v" + name,
                   {0xc4,u8(0xe0 | map),u8(0xf1 | ll << 2),op}, false, imm);
          if (!avx512 || (ll < 2 && !(ebx7 & bit_AVX512VL))) continue;
          bool logic = op == 0xdb || op == 0xdf;
          if (mul ? !vpclmul : !logic && !(ebx7 & bit_AVX512BW)) continue;
          for (bool w : {false, true}) {
            if (!w && !logic) continue;
            auto label = "EVEX." + bits + " v" + name + (logic ? (w ? "q" : "d") : "");
            Bytes code{0x62,u8(0xf0 | map),u8(w ? 0xf5 : 0x75),u8(8 | ll << 5),op};
            packed(label, code, false, imm);
            if (logic && mem) {
              code[3] |= 0x10;
              packed(label + " broadcast", code, false);
            }
          }
        }
      }
      if (ecx1 & bit_SSE4_1) {
        packed("legacy pblendvb", {0x66,0x0f,0x38,0x10}, true, -1, 0);
        packed("legacy pblendw", {0x66,0x0f,0x3a,0x0e}, true, 0xa5);
      }
      if (avx) for (int ll : {0,1}) {
        if (ll && !(ebx7 & bit_AVX2)) continue;
        auto bits = std::to_string(128 << ll);
        // /is4 selects register 3 with both unused fields set.
        packed("VEX." + bits + " vpblendvb", {0xc4,0xe3,u8(0x71 | ll << 2),0x4c},
               false, 0xbf, 3);
        packed("VEX." + bits + " vpblendw", {0xc4,0xe3,u8(0xf1 | ll << 2),0x0e},
               false, 0xa5);
      }
    }

    // MMX word index 3 and XMM word index 7 both use imm8=FFh.
    add("pinsrw mm7,si", {0xd9,0xeb, 0xbe,0x23,0x81, 0x0f,0xc4,0xfe,0xff},
        true, false, false);
    ts.back().x87 = true;
    add("pextrw esi,mm7", {0xd9,0xeb, 0x0f,0xc5,0xf7,0xff}, true, false, false);
    ts.back().x87 = true;
    for (u8 op : {0xc4, 0xc5, 0x14, 0x15, 0x16, 0x20, 0x22}) {
      bool short_map = op == 0xc4 || op == 0xc5;
      bool insert = op == 0xc4 || op == 0x20 || op == 0x22;
      auto element = [&](std::string form, Bytes prefix, bool legacy) {
        // Insert into xmm0, taking the other elements from xmm1 on AVX.
        // Extract xmm2 into ESI (C5 uses ModR/M.reg for the destination).
        Bytes code = {0x66,0xbe,0x56,0x78,0xab,0xcd};
        code.insert(code.end(), prefix.begin(), prefix.end());
        code.insert(code.end(), {op, u8(insert ? 0xc6 : op == 0xc5 ? 0xf2 : 0xd6), 0xff});
        add(std::format("{} element {:02x}", form, op), code, legacy, insert, false);
      };
      u8 map = short_map ? 1 : 3;
      if (short_map) element("legacy", {0x66,0x0f}, true);
      else if (ecx1 & bit_SSE4_1) element("legacy", {0x66,0x0f,0x3a}, true);
      if (avx)
        element("VEX", {0xc4, u8(0xe0 | map), u8(insert ? 0x71 : 0x79)}, false);
      if (avx512 && (ebx7 & (op == 0x16 || op == 0x22 ? bit_AVX512DQ : bit_AVX512BW)))
        element("EVEX", {0x62, u8(0xf0 | map), u8(insert ? 0x75 : 0x7d), 8}, false);
    }

    // EXTRACTPS always writes a dword. Use the last four bytes of SS
    // and then overrun by one byte. Only legacy SSE runs in VM86.
    auto extract = [&](std::string name, Bytes prefix, bool legacy) {
      for (int delta : {-1, 0, 1}) {
        bool reg = delta < 0;
        Bytes op;
        if (!reg) op = {0xbd, u8(0xfc + delta), 0xff}; // mov bp,0xfffc or 0xfffd
        op.insert(op.end(), prefix.begin(), prefix.end());
        op.push_back(0x17);
        if (reg) op.push_back(0xd0); // eax,xmm2
        else op.insert(op.end(), {0x56, 0}); // [bp+0],xmm2
        op.push_back(0xff);
        add(name + (reg ? " eax" : delta ? " over SS limit" : " at SS limit"),
            op, legacy, false, false);
        if (delta == 1 && (!vm86 || legacy)) ts.back().vector = 12;
      }
    };
    if (ecx1 & bit_SSE4_1) extract("extractps", {0x66,0x0f,0x3a}, true);
    if (avx) extract("VEX vextractps", {0xc4,0xe3,0x79}, false);
    if (avx512) extract("EVEX vextractps", {0x62,0xf3,0x7d,8}, false);

    // Implicit DS:DI stores check the entire range, including a last
    // byte whose mask bit is clear. CS is readable but not writable.
    auto maskmov = [&](std::string name, Bytes code, bool mmx, bool legacy) {
      for (int delta : {-1, 0, 1}) {
        if (vm86 && delta < 0) continue;
        int pos = 0x10000 - (mmx ? 8 : 16) + (delta > 0);
        Bytes op;
        if (mmx) op = {0x0f, 0x6f, 0x0d, 0x0f, 0x6f, 0x55, 8}; // mm1, mm2 from [di]
        op.insert(op.end(), {0xbf, u8(pos), 0xff}); // mov di,pos
        op.insert(op.end(), code.begin(), code.end());
        add(name + (delta < 0 ? " read-only DS" : delta ? " over DS limit" : " at DS limit"),
            op, legacy, false, true);
        Test &t = ts.back();
        if (!mmx) t.simd_reads = 6; // xmm1, xmm2
        if (!vm86 && delta >= 0) {
          t.code[0] = 0x16; // load DS from the writable SS
          t.patches[0].first = VM_STACK + 0x400;
        }
        if (delta && (!vm86 || legacy)) t.vector = 13;
      }
    };
    maskmov("maskmovq", {0x0f, 0xf7, 0xca}, true, true);
    maskmov("maskmovdqu", {0x66, 0x0f, 0xf7, 0xca}, false, true);
    if (avx) maskmov("vmaskmovdqu", {0xc5, 0xf9, 0xf7, 0xca}, false, false);
    if (ecx1 & bit_SSE4_1)
      add("mpsadbw", {0x66,0x0f,0x3a,0x42,0x05,0x07}, true, true, true);
    if (avx)
      add("vmpsadbw xmm", {0xc4,0xe3,0x71,0x42,0x05,0x07}, false, true, true);
    if (avx && (ebx7 & bit_AVX2))
      add("vmpsadbw ymm", {0xc4,0xe3,0x75,0x42,0x05,0x26}, false, true, true);

    // MMX destinations are visible in the physical x87 registers.
    // Each widening load ends at the segment limit, so reading the
    // destination width for the memory operand would fault.
    packed_select_forms(false, ecx1 & bit_SSE4_1, avx, avx && (ebx7 & bit_AVX2),
                        avx512, ebx7 & bit_AVX512VL, ebx7 & bit_AVX512BW,
        [&](PackedSelect op, std::string name, Bytes prefix, int bytes) {
      bool legacy = prefix[0] != 0xc4 && prefix[0] != 0x62;
      bool bcast = prefix[0] == 0x62 && op.compare() && op.src >= 4;
      for (int kind = 0; kind <= (op.mask() ? 0 : bcast ? 2 : 1); kind++) {
        Bytes code;
        if (bytes == 8) {
          code = {0xd9, 0xeb}; // FLDPI puts a value in MM7
          if (!kind) code.insert(code.end(), {0xf2, 0x0f, 0xd6, 0xd2}); // mm2 from xmm2
        }
        if (kind == 2) prefix[3] |= 0x10;
        code.insert(code.end(), prefix.begin(), prefix.end());
        int reg = bytes == 8 && op.compare() ? 7 : 0;
        code.push_back((reg << 3) | (kind ? 5 : 0xc2));
        int pos = 0x400;
        if (kind && !op.compare()) pos = 0x10000 - bytes / op.dst * op.src;
        add(name + (kind == 2 ? " broadcast" : kind ? " [di]" : " reg"),
            code, legacy, op.compare(), kind, {0xbf, u8(pos), u8(pos >> 8)}, pos);
        if (bytes == 8) {
          ts.back().x87 = true;
          ts.back().simd_reads = kind ? 0 : 4;
        }
      }
    });
    // For MMX destinations copy both dwords to XMM3 for comparison.
    for (bool pd : {false, true}) {
      for (u8 opcode : {0x2a, 0x2c, 0x2d}) {
        for (bool mem : {false, true}) {
          std::string name = opcode == 0x2a ? (pd ? "cvtpi2pd" : "cvtpi2ps")
                           : opcode == 0x2c ? (pd ? "cvttpd2pi" : "cvttps2pi")
                                            : (pd ? "cvtpd2pi" : "cvtps2pi");
          Bytes code;
          if (opcode == 0x2a && !mem)
            code = {0x0f, 0x6f, 0x15};  // movq mm2,[di]
          if (pd) code.push_back(0x66);
          code.insert(code.end(), {0x0f, opcode, u8(mem ? 5 : 0xc2)});
          if (opcode != 0x2a)
            code.insert(code.end(), {0xf3, 0x0f, 0xd6, 0xd8});  // movq2dq xmm3,mm0
          add(name + (mem ? " [di]" : " reg"), code, true, false, mem || opcode == 0x2a);
        }
      }
    }
    // Integer compare-to-mask, compression and conflict detection.
    // In 16-bit code r/m=5 names [DI]. Use SS for stores because
    // the data segment above is a readable code segment.
    if (avx512) for (int ll : {0, 1, 2}) {
      if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
      for (u8 op : {0x1e, 0x1f, 0x3e, 0x3f, 0x63, 0x8b, 0xc4}) {
        if ((op == 0x3e || op == 0x3f) && !(ebx7 & bit_AVX512BW)) continue;
        if (op == 0x63 && !model_only && !(leaf(7).ecx & bit_AVX512VBMI2)) continue;
        if (op == 0xc4 && !(ebx7 & bit_AVX512CD)) continue;
        const bool cmp = op < 0x40, store = op == 0x63 || op == 0x8b;
        for (bool w : {false, true}) for (bool mem : {false, true}) {
          Bytes code{0x62, u8(cmp ? 0xf3 : 0xf2), u8((w << 7) | (cmp ? 0x75 : 0x7d)),
                     u8(8 | (ll << 5)), op, u8(mem ? 5 : 0xc2)};
          if (cmp) code.push_back(1);
          if (store) {
            code.back() = mem ? 0x15 : 0xd0;  // source is register 2
            if (mem) code.insert(code.begin(), 0x36);
          }
          auto label = std::format("vpc EVEX.{} {:02x} W={} {}", 128 << ll, op, w, mem ? "[di]" : "reg");
          add(label, code, false, cmp, mem);
          if (store && mem && !vm86) ts.back().simd_reads = 4;
        }
      }
    }
    // The same [DI] operand serves MMX, vector and opmask results.
    auto packed = [&](std::string name, u8 op, int bytes) {
      bool quad = bytes == 8;
      if (!quad) {
        add("mmx " + name, {0x0f,0x6f,0x45,8, 0x0f,op,5}, true, false, true);
        ts.back().x87 = true;
      }
      Bytes code = {0x66, 0x0f};
      if (quad) code.push_back(0x38);
      code.insert(code.end(), {op, 5});
      add("legacy " + name, code, true, true, true);
      if (!avx) return;
      u8 map = quad ? 2 : 1;
      add("VEX.128 " + name, {0xc4,u8(0xe0 | map),0x71,op,5}, false, true, true);
      if (ebx7 & bit_AVX2)
        add("VEX.256 " + name, {0xc4,u8(0xe0 | map),0x75,op,5}, false, true, true);
      if (!avx512 || (bytes < 4 && !(ebx7 & bit_AVX512BW))) return;
      for (int ll : {0, 1, 2}) {
        if (ll < 2 && !(ebx7 & bit_AVX512VL)) continue;
        Bytes evex = {0x62,u8(0xf0 | map),u8(quad ? 0xf5 : 0x75),u8(8 | ll << 5),op,5};
        add("EVEX." + std::to_string(128 << ll) + " " + name, evex, false, true, true);
      }
    };
    packed("pcmpeqb", 0x74, 1);
    packed("pcmpeqw", 0x75, 2);
    packed("pcmpeqd", 0x76, 4);
    if (ecx1 & bit_SSE4_1) packed("pcmpeqq", 0x29, 8);
    packed("pcmpgtb", 0x64, 1);
    packed("pcmpgtw", 0x65, 2);
    packed("pcmpgtd", 0x66, 4);
    if (ecx1 & bit_SSE4_2) packed("pcmpgtq", 0x37, 8);

    // Explicit lengths and index results still use 32-bit registers.
    for (u8 op : {0x60, 0x61, 0x62, 0x63}) {
      std::string name = std::string("pcmp") + (op & 2 ? "i" : "e") + (op & 1 ? "stri" : "strm");
      for (bool vex : {false, true}) {
        if (vex ? !avx : !(ecx1 & bit_SSE4_2)) continue;
        Bytes code;
        if (!(op & 2))
          code = {0x66,0xb8,3,0,1,0, 0x66,0xba,5,0,0,0}; // EAX=10003h, EDX=5
        if (vex) code.insert(code.end(), {0xc4,0xe3,0x79});
        else code.insert(code.end(), {0x66,0x0f,0x3a});
        code.insert(code.end(), {op, 0x0d, 0x59}); // xmm1,[di],imm8
        add((vex ? "VEX.128 " : "legacy ") + name, code, !vex, false, true);
        if (!vex || !vm86) ts.back().simd_reads = 2;
      }
    }

    // Use exact special results for the reciprocal instructions.
    // MOVUPS supplies the register input without needing AVX in VM86.
    struct Unary { const char *name; u8 op; bool scalar; };
    for (Unary u : {Unary{"rcpps",0x53,false}, {"rcpss",0x53,true},
                    {"rsqrtps",0x52,false}, {"rsqrtss",0x52,true},
                    {"roundpd",9,false}, {"roundps",8,false},
                    {"roundsd",11,true}, {"roundss",10,true}}) {
      bool round = u.op < 0x10;
      if (round && !(ecx1 & bit_SSE4_1)) continue;
      for (bool mem : {false, true}) {
        auto emit = [&](std::string tag, Bytes op, bool legacy) {
          if (!round && !mem) op.insert(op.begin(), {0x0f,0x10,0x15}); // xmm2,[di]
          op.insert(op.end(), {u.op, u8(mem ? 5 : 0xc2)});
          if (round) op.push_back(2);
          add(tag + u.name + (mem ? " [di]" : " reg"), op, legacy, u.scalar, mem || !round);
          if (!round) {
            u32 first = u.op == 0x53 ? 0x7e800000 : 0xbf800000;
            u32 input[] = {first, 0x80000001, 0x7f800001, 0xff800000,
                           0, 0x80000000, 0x7f800000, 0xffc00456};
            memcpy(ts.back().patches.back().second.data(), input, sizeof(input));
          }
        };
        Bytes op;
        if (round) op = {0x66,0x0f,0x3a};
        else if (u.scalar) op = {0xf3,0x0f};
        else op = {0x0f};
        emit("legacy ", op, true);
        if (avx) {
          u8 p = (u.scalar ? 0x70 : 0x78) | (round ? 1 : u.scalar ? 2 : 0);
          u8 map = round ? 0xe3 : 0xe1;
          emit("VEX.128 ", {0xc4,map,p}, false);
          if (!u.scalar) emit("VEX.256 ", {0xc4,map,u8(p | 4)}, false);
        }
      }
    }

    // Encode each form twice, once with register 2 and once with [DI].
    // In 32-bit addressing r/m=5 would consume an absolute disp32 instead.
    auto forms = [&](std::string name, u8 map, u8 pp, u8 op, bool w, bool scalar = false) {
      // AESKEYGENASSIST, AESIMC and PHMINPOSUW reserve vvvv.
      bool binary = !(map == 3 && op == 0xdf) && !(map == 2 && (op == 0xdb || op == 0x41));
      bool comi = map == 1 && (op == 0x2e || op == 0x2f);
      bool madd = (map == 1 && op == 0xf5) || (map == 2 && op == 4);
      bool ph = map == 2 && op >= 1 && op <= 7 && !madd;
      bool aes_round = map == 2 && op >= 0xdc && op <= 0xdf;
      bool horizontal = map == 1 && (op == 0x7c || op == 0x7d);
      for (bool mem : {false, true}) {
        auto emit = [&](const std::string &tag, Bytes code, bool legacy = false) {
          // V(U)COMISD/SS read XMM1 via ModR/M.reg and reserve vvvv.
          u8 reg = comi && !legacy ? 1 : 0;
          code.insert(code.end(), {op, u8((reg << 3) | (mem ? 5 : 0xc2))});
          if (op == 0xc2) code.push_back(legacy ? 1 : 0x11); // LT_OS or LT_OQ
          if (map == 3) code.push_back(0x1b); // AESKEYGENASSIST and GFNI affine
          add(tag + name + (mem ? " [di]" : " reg"), code, legacy, binary, mem);
          if (scalar && legacy) ts.back().xmm0_bytes = w ? 8 : 4;
        };
        constexpr u8 prefix[] = {0, 0x66, 0xf3, 0xf2};
        Bytes code;
        if (pp) code.push_back(prefix[pp]);
        code.push_back(0x0f);
        if (map > 1) code.push_back(map == 2 ? 0x38 : 0x3a);
        emit("legacy ", code, true);
        u8 p = (binary && !comi ? 0x70 : 0x78) | pp;
        if (map == 3 && binary) p |= 0x80; // GFNI affine needs VEX.W=1
        if (avx) {
          emit("VEX.128 ", {0xc4, u8(0xe0 | map), p});
          if (!scalar && binary && (!aes_round || vaes) && (!(ph || madd) || (ebx7 & bit_AVX2)))
            emit("VEX.256 ", {0xc4, u8(0xe0 | map), u8(p | 4)});
        }
        if (!avx512 || !binary || op == 0xd0 || horizontal || (aes_round && !vaes)) continue;
        if (ph || (madd && !(ebx7 & bit_AVX512BW))) continue;
        if (op >= 0x54 && op <= 0x57 && !(ebx7 & bit_AVX512DQ)) continue;
        for (int ll = 0; ll <= (scalar ? 0 : 2); ll++) {
          if (ll < 2 && !scalar && !(ebx7 & bit_AVX512VL)) continue;
          std::string tag = "EVEX." + std::to_string(128 << ll) + " ";
          Bytes evex = {0x62, u8(0xf0 | map), u8(p | 4 | (w ? 128 : 0)), u8(8 | ll << 5)};
          emit(tag, evex);
          if (mem && !scalar && !madd && (map == 1 || map == 3)) {
            evex[3] |= 0x10;
            emit(tag + "broadcast ", evex);
          }
        }
      }
    };
    if (ecx1 & bit_SSE4_1) forms("phminposuw", 2, 1, 0x41, false);
    auto integer = [&](std::string name, u8 op) {
      bool wd = op == 0xf5;
      for (bool mem : {false, true}) {
        // FLDPI and FLD1 initialize the MM7 and MM6 physical slots.
        Bytes code = {0xd9,0xeb, 0xd9,0xe8, 0x0f};
        if (!wd) code.push_back(0x38);
        code.insert(code.end(), {op, u8(mem ? 0x3d : 0xfe)});
        add("MMX " + name + (mem ? " [di]" : " reg"), code, true, false, mem);
        ts.back().simd_reads = 0;
        ts.back().x87 = true;
      }
      forms(name, wd ? 1 : 2, 1, op, false);
    };
    integer("pmaddwd", 0xf5);
    if (ecx1 & bit_SSSE3) {
      integer("phaddw", 1);
      integer("phaddd", 2);
      integer("phaddsw", 3);
      integer("pmaddubsw", 4);
      integer("phsubw", 5);
      integer("phsubd", 6);
      integer("phsubsw", 7);
    }
    forms("addpd", 1, 1, 0x58, true);
    forms("addps", 1, 0, 0x58, false);
    forms("addsd", 1, 3, 0x58, true, true);
    forms("addss", 1, 2, 0x58, false, true);
    forms("subpd", 1, 1, 0x5c, true);
    forms("subps", 1, 0, 0x5c, false);
    forms("subsd", 1, 3, 0x5c, true, true);
    forms("subss", 1, 2, 0x5c, false, true);
    forms("cmppd", 1, 1, 0xc2, true);
    forms("cmpps", 1, 0, 0xc2, false);
    forms("cmpsd", 1, 3, 0xc2, true, true);
    forms("cmpss", 1, 2, 0xc2, false, true);
    forms("comisd", 1, 1, 0x2f, true, true);
    forms("comiss", 1, 0, 0x2f, false, true);
    forms("ucomisd", 1, 1, 0x2e, true, true);
    forms("ucomiss", 1, 0, 0x2e, false, true);
    if (model_only || (leaf(7).ecx & bit_GFNI)) {
      forms("gf2p8affineinvqb", 3, 1, 0xcf, true);
      forms("gf2p8affineqb", 3, 1, 0xce, true);
      forms("gf2p8mulb", 2, 1, 0xcf, false);
    }
    if (ecx1 & bit_SSE3) {
      forms("haddpd", 1, 1, 0x7c, false);
      forms("haddps", 1, 3, 0x7c, false);
      forms("hsubpd", 1, 1, 0x7d, false);
      forms("hsubps", 1, 3, 0x7d, false);
      forms("addsubpd", 1, 1, 0xd0, false);
      forms("addsubps", 1, 3, 0xd0, false);
    }
    if (ecx1 & bit_AES) {
      forms("aesdec", 2, 1, 0xde, false);
      forms("aesdeclast", 2, 1, 0xdf, false);
      forms("aesenc", 2, 1, 0xdc, false);
      forms("aesenclast", 2, 1, 0xdd, false);
      forms("aesimc", 2, 1, 0xdb, false);
      forms("aeskeygenassist", 3, 1, 0xdf, false);
    }
    forms("andnpd", 1, 1, 0x55, true);
    forms("andnps", 1, 0, 0x55, false);
    forms("andpd", 1, 1, 0x54, true);
    forms("andps", 1, 0, 0x54, false);
    forms("xorpd", 1, 1, 0x57, true);
    forms("xorps", 1, 0, 0x57, false);
    forms("maxpd", 1, 1, 0x5f, true);
    forms("maxps", 1, 0, 0x5f, false);
    forms("maxsd", 1, 3, 0x5f, true, true);
    forms("maxss", 1, 2, 0x5f, false, true);
    forms("minpd", 1, 1, 0x5d, true);
    forms("minps", 1, 0, 0x5d, false);
    forms("minsd", 1, 3, 0x5d, true, true);
    forms("minss", 1, 2, 0x5d, false, true);
    forms("divpd", 1, 1, 0x5e, true);
    forms("divps", 1, 0, 0x5e, false);
    forms("divsd", 1, 3, 0x5e, true, true);
    forms("divss", 1, 2, 0x5e, false, true);
    forms("mulpd", 1, 1, 0x59, true);
    forms("mulps", 1, 0, 0x59, false);
    forms("mulsd", 1, 3, 0x59, true, true);
    forms("mulss", 1, 2, 0x59, false, true);

    // BLENDVPS/PD use XMM0 as both mask and destination here. In a
    // 16-bit code segment the VEX /is4 byte BFh names mask register 3.
    auto binary_3a = [&](std::string name, u8 sse, u8 vex, bool variable) {
      for (bool mem : {false, true}) {
        u8 rm = mem ? 5 : 0xc2;
        std::string suffix = mem ? " [di]" : " reg";
        if (ecx1 & bit_SSE4_1) {
          Bytes code = {0x66, 0x0f, u8(variable ? 0x38 : 0x3a), sse, rm};
          if (!variable) code.push_back(0x95);
          add("legacy " + name + suffix, code, true, true, mem);
          if (variable) ts.back().blend_mask = 0;
        }
        if (avx) {
          for (bool wide : {false, true}) {
            if (wide && vex == 0x41) continue; // VDPPD is 128-bit only.
            Bytes code = {0xc4, 0xe3, u8(wide ? 0x75 : 0x71), vex, rm, u8(variable ? 0xbf : 0x95)};
            add((wide ? "VEX.256 " : "VEX.128 ") + name + suffix, code, false, true, mem);
            if (variable && !vm86) ts.back().blend_mask = 3;
          }
        }
      }
    };
    binary_3a("blendpd", 0x0d, 0x0d, false);
    binary_3a("blendps", 0x0c, 0x0c, false);
    binary_3a("blendvpd", 0x15, 0x4b, true);
    binary_3a("blendvps", 0x14, 0x4a, true);
    binary_3a("dppd", 0x41, 0x41, false);
    binary_3a("dpps", 0x40, 0x40, false);

    // Legacy scalar operations only check four or eight bytes against
    // the segment limit. With OSFXSR clear, #UD takes priority over #GP.
    for (int bytes : {4, 8}) for (bool over : {false, true}) {
      int pos = 0x10000 - bytes + over;
      add(std::string(bytes == 4 ? "addss" : "addsd") + (over ? " over limit" : " at limit"),
          {u8(bytes == 4 ? 0xf3 : 0xf2), 0x0f, 0x58, 5}, true, true, true,
          {0xbf, u8(pos), 0xff}, pos);
      ts.back().xmm0_bytes = bytes;
      if (over) ts.back().vector = 13;
    }
    add("addps OSFXSR=0", {0x0f, 0x58, 5}, true, true, true, {0xbf, 1, 4});
    ts.back().cr4 &= ~0x200;
    ts.back().vector = 6;

    if (vm86 || !avx512) continue;
    // SDM Vol. 2A Table 2-1 and §2.7.5. A 16-bit address has no SIB.
    // BP bases select SS. Only disp8 scales with the EVEX tuple size.
    auto address = [&](const char *name, Bytes setup, Bytes rm, bool broadcast = false,
                       u32 pos = 0x400) {
      Bytes op = {0x62, 0xf1, 0x74, u8(broadcast ? 0x58 : 0x48), 0x58};
      op.insert(op.end(), rm.begin(), rm.end());
      add(std::string("vaddps zmm ") + name, op, false, true, true, setup, pos);
    };
    address("[bx+si] wrap", {0xbb,0xf0,0xff, 0xbe,0x10,4}, {0x00});
    address("[si]", {0xbe,0,4}, {0x04});
    address("[disp16]", {}, {0x06,0,4});
    address("[bx+di+333h]", {0xbb,0x4d,0, 0xbf,0x80,0}, {0x81,0x33,3});
    address("[bp+si+440h] wrap", {0xbd,0,0xff, 0xbe,0xc0,0}, {0x42,0x11}, false,
            VM_STACK - VM_CODE + 0x400);
    address("[bx-4] broadcast", {0xbb,4,4}, {0x47,0xff}, true);
    address("[di] over limit", {0xbf,0xc1,0xff}, {0x05});
    ts.back().vector = 13;
    address("[bp+di] over limit", {0xbd,0x80,0xff, 0xbf,0x41,0}, {0x03});
    ts.back().vector = 12;
    add("vmovups [bp-64],zmm1", {0x62,0xf1,0x7c,0x48,0x11,0x4e,0xff},
        false, true, true, {0xbd,0x40,4});
    add("vaddps zmm [disp32]", {0x67,0x62,0xf1,0x74,0x48,0x58,5,0,4,0,0},
        false, true, true, {});
  }
}

// Check the architecture and the hardware observation independently.
// --gate-rf still compares the two raw results, including the saved RF.
static bool check_gate_rf(const Test &t, const Result &r, Bytes mem, u32 fill, bool hardware) {
  const u32 flags = t.flags | (fill & ARITH);
  const bool rf = !(hardware && t.invalid_ss1 && __builtin_cpu_is("amd"));
  const u32 frame[] = {t.error, t.ip, 0x23, flags | (u32(rf) << 16), u16(t.sp), 0x2b};
  memcpy(mem.data() + KERNEL_SP - sizeof(frame), frame, sizeof(frame));
  const auto [a, b] = std::mismatch(mem.begin() + ENTRY_SP, mem.end(), r.mem.begin() + ENTRY_SP);
  bool ok = a == mem.end() && r.ip == HANDLERS + t.vector * 16 + 1 &&
            r.gpr[4] == KERNEL_SP - sizeof(frame) && r.cr2 == 0 && r.flags == flags;
  printf("  RF frame %s %s %s expected #%u error=%x RF=%d\n",
         ok ? "PASS" : "FAIL", hardware ? "KVM" : "Sail", t.name.c_str(), t.vector, t.error, rf);
  if (a != mem.end())
    fprintf(stderr, "  memory[%x] expected=%02x actual=%02x\n", unsigned(a - mem.begin()), *a, *b);
  return ok;
}

// Both manuals require #TS. On the AMD KVM host a short TSS
// instead resumes at the following INT3, without switching tasks.
// --task-limit compares both raw results and reports the difference.
static bool check_task_limit(const Test &t, const Result &r, Bytes mem, u32 fill, bool hardware) {
  const bool skipped = hardware && __builtin_cpu_is("amd");
  const u32 flags = t.flags | (fill & ARITH);
  const u32 ip = skipped ? t.ip + t.code.size() + 1 : t.ip;
  const unsigned vector = skipped ? 3 : 10;
  const bool vm = t.vm86_frame;
  const u32 frame[] = {t.error, ip, vm ? t.cs : 0x23U, flags | (skipped ? 0 : 1U << 16),
                       vm ? t.sp : u16(t.sp), vm ? VM_STACK >> 4 : 0x2bU,
                       0x4000, 0x5000, 0x6000, 0x7000};
  const u32 size = ((vm ? 10 : 6) - skipped) * 4;
  memcpy(mem.data() + KERNEL_SP - size, frame + skipped, size);
  bool ok = r.ip == HANDLERS + vector * 16 + 1 && r.cr2 == 0 && r.flags == (flags & ~VM_FLAG)
         && std::equal(mem.begin() + ENTRY_SP, mem.end(), r.mem.begin() + ENTRY_SP);
  for (unsigned i = 0; i < 8; ++i)
    ok &= r.gpr[i] == (i == 4 ? KERNEL_SP - size : fill);
  printf("  TSS limit %s %s %s expected #%u ip=%x\n", ok ? "PASS" : "FAIL",
         hardware ? "KVM" : "Sail", t.name.c_str(), vector, ip);
  return ok;
}

// SDM Vol. 2C p. 5-163 and APM Vol. 3 pp. 11, 502 require #UD
// for LOCK or VM86. Zen 4 still executes the memory form of VERW;
// Zen 2 raises the #UD.
static void add_verw_tests(std::vector<Test> &ts) {
  for (bool vm : {false, true}) for (bool lock : {false, true}) {
    for (u8 sel : {0, 0x18}) {
      Test t{std::format("{} {}VERW SS:FFFE selector={:x}",
                         vm ? "vm86" : "protected16", lock ? "LOCK " : "", sel), {0x36}};
      if (lock) t.code.push_back(0xf0);
      t.code.insert(t.code.end(), {0x0f,0,0x2e,0xfe,0xff});
      if (!vm) t.flags &= ~VM_FLAG;
      t.vm86_frame = vm;
      t.vector = vm || lock ? 6 : 3;
      // TR already caches the TSS. Give selector 18h a writable
      // DPL 3 data descriptor within the VM86 fixture's GDT limit.
      t.patches.push_back({GDT + 24, {0xff,0xff,0,0,0,0xf3,0xcf,0}});
      t.patches.push_back({VM_STACK + 0xfffe, {sel,0}});
      ts.push_back(std::move(t));
    }
  }
}

// Check the entire saved frame and the flags after interrupt entry.
// Normal completion reaches INT3. #UD saves the original IP and sets RF.
// AMD hardware may take either outcome (add_verw_tests).
static bool check_verw(const Test &t, const Result &r, Bytes mem, u32 fill, bool hardware) {
  const bool complete = t.vector == 3 || (hardware && __builtin_cpu_is("amd") &&
                                          r.ip == HANDLERS + 3 * 16 + 1);
  const bool writable = mem[VM_STACK + 0xfffe] == 0x18;
  const unsigned vector = complete ? 3 : 6;
  u32 flags = t.flags | (fill & ARITH);
  if (complete) flags = (flags & ~0x40U) | (u32(writable) << 6);
  const u32 ip = t.ip + (complete ? u32(t.code.size()) + 1 : 0);
  const bool vm = t.vm86_frame;
  const u32 frame[] = {ip, vm ? t.cs : 0x23U, flags | (u32(!complete) << 16),
                       vm ? t.sp : u16(t.sp), vm ? VM_STACK >> 4 : 0x2bU,
                       0x4000, 0x5000, 0x6000, 0x7000};
  const u32 size = vm ? sizeof(frame) : 5 * sizeof(u32);
  memcpy(mem.data() + KERNEL_SP - size, frame, size);
  std::array<u32, 8> gpr;
  gpr.fill(fill);
  gpr[4] = KERNEL_SP - size;
  const auto [a, b] = std::mismatch(mem.begin() + ENTRY_SP, mem.end(), r.mem.begin() + ENTRY_SP);
  bool ok = a == mem.end() && r.ip == HANDLERS + vector * 16 + 1 && r.gpr == gpr &&
            r.seg == std::array<u16, 6>{0, 8, 16, 0, 0, 0} && r.cr2 == 0 &&
            r.flags == (flags & ~VM_FLAG);
  printf("  VERW frame %s %s %s fill=%x expected #%u ZF=%u\n",
         ok ? "PASS" : "FAIL", hardware ? "KVM" : "Sail", t.name.c_str(), fill, vector, (flags >> 6) & 1);
  if (a != mem.end())
    fprintf(stderr, "  memory[%x] expected=%02x actual=%02x\n", unsigned(a - mem.begin()), *a, *b);
  return ok;
}

// Compare the raw results separately. KVM emulates the I/O after
// interception and may complete a transfer where Sail raises #AC.
static void add_io_ac_tests(std::vector<Test> &ts) {
  for (bool vm : {false, true}) for (bool input : {false, true})
    for (int bytes : {1, 2, 4}) for (int pos : {1, 2, 4, 0xfff, 0x1001, 0xffff})
      for (bool rep : {false, true}) for (bool ac : {false, true}) {
        // Load DS and ES from SS, set DX, DI or SI, and CX=1. The
        // transfer can cross a page boundary but never spans iterations.
        Test t{std::format("{} {}{}{} offset={:x} AC={}", vm ? "vm86" : "protected16",
                           rep ? "rep " : "", input ? "ins" : "outs", bytes * 8, pos, ac),
               {0x16,0x1f,0x16,0x07, 0xba,0xe0,0, u8(input ? 0xbf : 0xbe),
                u8(pos),u8(pos >> 8), 0xb9,1,0}};
        if (bytes == 4) t.code.push_back(0x66);
        if (rep) t.code.push_back(0xf3);
        t.code.push_back((input ? 0x6c : 0x6e) + (bytes != 1));
        t.flags = (vm ? VM_FLAG | 0x3000 : 0) | (u32(ac) << 18) | 2;
        t.vm86_frame = vm;
        t.allow_io = t.alignment_mask = true;
        t.patches.push_back({PT + (VM_STACK / 4096 + 1) * 4, {0,0,0,0}});
        if (pos + bytes > 0x10000) t.vector = 13;
        else if (ac && pos % bytes) t.vector = 17;
        else if (pos < 0x2000 && pos + bytes > 0x1000) {
          t.vector = 14;
          t.error = input ? 6 : 4;
        }
        ts.push_back(std::move(t));
      }
}

// SDM Vol.2A p.3-472 rejects a VM86 transfer to any of these targets
// with #GP(CS). Xeon sets CS.A first, and consults SS1 or SS2 before
// rejecting a nonconforming handler at the wrong privilege level.
static void add_int_target_tests(std::vector<Test> &ts) {
  for (u8 access : {0x9e, 0xba, 0xda, 0xfa}) {
    Test t{std::format("VM86 INT target access={:x}", access), {0xcd,0x21}};
    t.ring1_gate = true;
    t.vector = 13;
    t.error = 0x30;
    t.patches.push_back({IDT + 8 * 0x21 + 2, {0x33}});
    t.patches.push_back({GDT + 48, {0xff,0xff,0,0,0,access,0xcf,0}});
    // SS1 is null. SS2 names an absent, writable DPL 2 segment.
    t.patches.push_back({TSS + 24, {0x3a}});
    t.patches.push_back({GDT + 56, {0xff,0xff,0,0,0,0x53,0xcf,0}});
    ts.push_back(std::move(t));
  }
}

static bool check_int_target(const Test &t, const Result &r, Bytes mem, u32 fill, bool hardware) {
  const bool xeon = hardware && __builtin_cpu_is("intel");
  const u8 access = mem[GDT + 53];
  const bool ts = xeon && access == 0xba, ss = xeon && access == 0xda;
  const unsigned vector = ts ? 10 : ss ? 12 : 13;
  const u32 error = ts ? 0 : ss ? 0x38 : 0x30;
  const u32 flags = t.flags | (fill & ARITH);
  const u32 frame[] = {error, t.ip, t.cs, flags | (1 << 16), t.sp, VM_STACK >> 4,
                       0x4000, 0x5000, 0x6000, 0x7000};
  memcpy(mem.data() + KERNEL_SP - sizeof(frame), frame, sizeof(frame));
  std::array<u32, 8> gpr;
  gpr.fill(fill);
  gpr[4] = KERNEL_SP - sizeof(frame);
  const bool ok = r.ip == HANDLERS + 16 * vector + 1 && r.flags == (flags & ~VM_FLAG) &&
                  r.gpr == gpr && r.seg == std::array<u16, 6>{0, 8, 16, 0, 0, 0} &&
                  r.cr2 == 0 &&
                  r.mem[GDT + 53] == (access | xeon) &&
                  std::equal(mem.begin() + ENTRY_SP, mem.end(), r.mem.begin() + ENTRY_SP);
  printf("  %s %s %s expected #%u error=%x CS.A=%u\n", ok ? "PASS" : "FAIL",
         hardware ? "KVM" : "Sail", t.name.c_str(), vector, error, unsigned(xeon));
  return ok;
}

// SDM Vol. 3A §5.4.1 and APM Vol. 2 §5.5.3. A reserved PDPTE
// faults at MOV CR (#GP) on Intel and at the load (#PF) on AMD.
// 3 means the load completed and reached INT3. Keep the two KVM
// observations separate from the manual's predictions.
struct PaeCase {
  const char *name;
  enum Setup { EnablePG, EnablePAE, Rewrite, ClearWP, Remove } setup;
  unsigned cr; // 0xff for INVLPG alone, which leaves EAX at 20h
  u32 value;
  unsigned sdm, apm, xeon, zen;
  bool activate() const { return setup == EnablePG || setup == EnablePAE; }
  u32 error(unsigned vec) const { return vec == 14 && setup != Remove ? 9 : 0; }
};

static constexpr PaeCase pae_cases[] = {
  //                                                 SDM APM Xeon Zen
  {"CR0.PG",       PaeCase::EnablePG,  0, 0x80000031, 13, 14, 13, 13},
  {"CR4.PAE",      PaeCase::EnablePAE, 4,       0x20, 13, 14, 13, 13},
  {"same CR3",     PaeCase::Rewrite,   3,    PD + 32, 13, 14, 13, 14},
  {"CR4.PSE",      PaeCase::Rewrite,   4,       0x30, 13, 14, 13, 13},
  {"CR4.PGE",      PaeCase::Rewrite,   4,       0xa0, 13, 14, 13, 13},
  {"INVLPG",       PaeCase::Rewrite,0xff,       0x20,  3, 14,  3, 14},
  {"same CR0",     PaeCase::Rewrite,   0, 0x80000031,  3, 14,  3, 14},
  {"CR4.OSFXSR",   PaeCase::Rewrite,   4,      0x220,  3, 14,  3, 14},
  {"set CR0.WP",   PaeCase::Rewrite,   0, 0x80010031,  3, 14, 13, 14},
  {"clear CR0.WP", PaeCase::ClearWP,   0, 0x80000031,  3, 14, 13, 14},
  {"CR0.WP P=0",   PaeCase::Remove,    0, 0x80010031,  3, 14, 14, 14},
  {"same CR3 P=0", PaeCase::Remove,    3,    PD + 32, 14, 14, 14, 14},
};

// Use the 32-bit monitor at CPL 0. The 32-byte aligned PDPT at PD+32
// leaves PD[0] intact until the transition from 32-bit paging.
static Test pae_test(const PaeCase &p) {
  Test t{std::string("legacy PAE ") + p.name, {}};
  t.vm86_frame = false;
  t.vector = __builtin_cpu_is("amd") ? p.apm : p.sdm;
  t.error = p.error(t.vector);
  Bytes table(32);
  store<u64>(table, 0, 0xb001);
  store<u64>(table, 8, p.activate() ? 0xb003 : 0xb001);
  t.patches.push_back({PD + 32, std::move(table)});
  t.patches.push_back({0xb000, Bytes{0xe3}}); // 2 MiB, identity, A/D preset
  Bytes code = {0xbc,0,0xa0,0,0,    // mov esp,KERNEL_SP (frame in compared RAM)
                0xbf,0,1,5,0x40};   // mov edi,40050100h
  // MOV CR leaves arithmetic flags undefined. Define them with
  // CMP EAX,EAX after each successful write, before any fault.
  auto cr = [&](unsigned n, u32 v) {
    code.insert(code.end(), {0xb8,u8(v),u8(v >> 8),u8(v >> 16),u8(v >> 24),
                             0x0f,0x22,u8(0xc0 | n << 3),0x39,0xc0});
  };
  if (p.setup == PaeCase::EnablePG) cr(0, 0x31);
  if (p.setup == PaeCase::ClearWP) cr(0, 0x80010031);
  cr(3, PD + 32);
  if (p.setup != PaeCase::EnablePAE) cr(4, 0x20);
  if (!p.activate()) {
    // Both slots alias 50100h. Rewrite only the high alias and drop
    // the TLB entry so a hit cannot conceal which PDPTE was used.
    code.insert(code.end(), {0x8b,0x1f,              // mov ebx,[edi]
                             0xc6,0x05,0x28,0x10,0,0,
                             u8(p.setup == PaeCase::Remove ? 0 : 3),
                             0x0f,0x01,0x3f});       // invlpg [edi]
  }
  if (p.cr != 0xff) cr(p.cr, p.value);
  code.insert(code.end(), {0x8b,0x0f,0xcc});         // mov ecx,[edi]; int3
  t.patches.push_back({ENTRY, std::move(code)});
  return t;
}

static bool check_pae(const PaeCase &p, const Test &t, const Result &r,
                      Bytes mem, u32 fill, bool hardware) {
  const unsigned vec = hardware ? (__builtin_cpu_is("amd") ? p.zen : p.xeon) : t.vector;
  const u32 end = ENTRY + t.patches.back().second.size();
  // #GP saves the MOV CR address. #PF saves the load after CMP.
  const u32 ip = end - (vec == 13 ? 8 : vec == 14 ? 3 : 0);
  const u32 frame[] = {p.error(vec), ip, 8, vec == 3 ? 0x46u : 0x10046u};
  const u32 size = vec == 3 ? 12 : 16;
  memcpy(mem.data() + KERNEL_SP - size, frame + (vec == 3), size);
  store<u64>(mem, PD + 40, p.setup == PaeCase::Remove ? 0xb000 : 0xb003);
  const u32 data = 0x89abcdef;
  const std::array<u32, 8> gpr{p.value, vec == 3 ? data : fill, fill,
                               p.activate() ? fill : data, KERNEL_SP - size,
                               fill, fill, 0x40050100};
  bool ok = r.ip == HANDLERS + vec * 16 + 1 && r.flags == 0x46 && r.gpr == gpr &&
            r.seg == std::array<u16, 6>{16, 8, 16, 16, 16, 16} &&
            r.cr2 == (vec == 14 ? 0x40050100U : 0) &&
            !memcmp(mem.data() + PD + 32, r.mem.data() + PD + 32, 32) &&
            std::equal(mem.begin() + ENTRY_SP, mem.end(), r.mem.begin() + ENTRY_SP);
  printf("  %s %s %s fill=%x expected #%u error=%x ip=%x actual #%u cr2=%x\n",
         ok ? "PASS" : "FAIL", hardware ? "KVM" : "Sail", t.name.c_str(),
         fill, vec, p.error(vec), ip, (r.ip - HANDLERS) / 16, r.cr2);
  return ok;
}

int main(int argc, char **argv) {
  bool model_only = false, check_reuse = false, observations = false, pae = false;
  bool gate_rf = false, verw = false, io_ac = false, task_limit = false, int_target = false;
  unsigned slice = 0, slices = 1;
  for (int i = 1; i < argc; i++) {
    std::string arg = argv[i];
    if (arg == "--model-only") {
      model_only = true;
    } else if (arg == "--gate-rf") {
      gate_rf = true;
    } else if (arg == "--check-gate-rf") {
      observations = gate_rf = true;
    } else if (arg == "--int-target") {
      int_target = true;
    } else if (arg == "--check-int-target") {
      observations = int_target = true;
    } else if (arg == "--verw") {
      verw = true;
    } else if (arg == "--check-verw") {
      observations = verw = true;
    } else if (arg == "--task-limit") {
      task_limit = true;
    } else if (arg == "--check-task-limit") {
      observations = task_limit = true;
    } else if (arg == "--io-ac") {
      io_ac = true;
    } else if (arg == "--pae") {
      pae = true;
    } else if (arg == "--check-pae") {
      observations = pae = true;
    } else if (arg == "--check-reuse") {
      check_reuse = true;
    } else if (!arg.starts_with("--slice=") ||
               sscanf(argv[i] + 8, "%u/%u", &slice, &slices) != 2 || slice >= slices) {
      fprintf(stderr, "usage: %s [--model-only] [--gate-rf|--check-gate-rf|"
                      "--int-target|--check-int-target|--verw|--check-verw|--io-ac|"
                      "--task-limit|--check-task-limit|--pae|--check-pae] "
                      "[--check-reuse] [--slice=K/N]\n", argv[0]);
      return 2;
    }
  }
  if (gate_rf + int_target + verw + io_ac + task_limit + pae > 1 || (observations && model_only)) return 2;
  if (!model_only && access("/dev/kvm", R_OK | W_OK)) return 77;
  std::optional<Kvm> guest;
  if (!model_only) guest.emplace();
  unsigned passed = 0, failed = 0, index = 0;
  std::vector<Test> all;
  if (pae) {
    for (const auto &p : pae_cases) all.push_back(pae_test(p));
  } else if (task_limit) {
    add_task_tests(all, true);
  } else if (gate_rf) {
    add_gate_tests(all, true);
  } else if (int_target) {
    add_int_target_tests(all);
  } else if (verw) {
    add_verw_tests(all);
  } else if (io_ac) {
    add_io_ac_tests(all);
  } else {
    all = tests(model_only);
    add_simd_tests(all, model_only);
  }
  for (const auto &t : all) {
    if (index++ % slices != slice) continue;
    u32 model_writes = 0, hardware_writes = 0;
    for (u32 fill : {0U, ~0U}) {
      Bytes mem = image(t, fill);
      Result m = run_model(t, mem, fill, !model_only);
      bool ok = m.ip == HANDLERS + t.vector * 16 + 1;
      if (t.invalid_ss1 || gate_rf)
        ok &= check_gate_rf(t, m, mem, fill, false);
      if (verw) ok &= check_verw(t, m, mem, fill, false);
      if (task_limit) ok &= check_task_limit(t, m, mem, fill, false);
      if (int_target) ok &= check_int_target(t, m, mem, fill, false);
      if (pae) ok &= check_pae(pae_cases[index - 1], t, m, mem, fill, false);
      // Require each byte to overwrite at least one of two distinct
      // sentinels on each side. Compare every specified bit as usual.
      auto check_env = [&](Result &r, u32 &writes, const char *which) {
        if (!t.env_addr) return;
        for (unsigned i = 0; i < t.env_undefined.size(); ++i) {
          if (!t.env_undefined[i]) continue;
          u32 addr = t.env_addr + i;
          if (r.mem[addr] != mem[addr]) writes |= 1u << i;
          if (fill && !(writes & (1u << i))) {
            fprintf(stderr, "%s: %s did not write memory[%x]\n", t.name.c_str(), which, addr);
            ok = false;
          }
          r.mem[addr] &= ~t.env_undefined[i];
        }
      };
      check_env(m, model_writes, "model");
      bool error = t.vector == 10 || t.vector == 11 || t.vector == 12 ||
                   t.vector == 13 || t.vector == 14 || t.vector == 17;
      if ((t.gate_type & 8) && t.vm86_frame) {
        const u8 *frame = m.mem.data() + monitor_stack_addr(t, m) + (error ? 4 : 0);
        u32 saved_flags;
        memcpy(&saved_flags, frame + 8, 4);
        ok &= (saved_flags & VM_FLAG) != 0;
        if (!(t.kernel_stack_flags & 4)) {
          u32 saved_esp;
          memcpy(&saved_esp, frame + 12, 4);
          ok &= (m.gpr[4] >> 16) == (saved_esp >> 16);
        }
      }
      if (error) {
        u32 saved = 0;
        memcpy(&saved, m.mem.data() + monitor_stack_addr(t, m),
               (t.gate_type & 8) ? 4 : 2);
        ok &= saved == t.error;
      }
      if (!model_only && !t.model_only) {
        Result hw = guest->execute(t, mem, fill);
        // On AMD a queued virtual NMI can survive KVM_SET_VCPU_EVENTS
        // with pending=0 and enter the next test before its first byte.
        if (hw.nmi.pending) guest.emplace();
        if (check_reuse) {
          // Check the reset before normalizing any undefined fields.
          Result fresh = Kvm().execute(t, mem, fill);
          if (fresh.gpr != hw.gpr || fresh.ip != hw.ip || fresh.flags != hw.flags ||
              fresh.seg != hw.seg || fresh.cr2 != hw.cr2 || fresh.mem != hw.mem ||
              fresh.nmi != hw.nmi ||
              fresh.simd.mxcsr != hw.simd.mxcsr || fresh.simd.zmm != hw.simd.zmm ||
              fresh.simd.k != hw.simd.k || memcmp(&fresh.fpu, &hw.fpu, sizeof(hw.fpu))) {
            fprintf(stderr, "%s: fresh and reused KVM states differ\n", t.name.c_str());
            ok = false;
          }
        }
        if (observations && !pae) {
          if (task_limit) {
            ok &= check_task_limit(t, hw, mem, fill, true) && m.seg == hw.seg;
          } else if (verw) ok &= check_verw(t, hw, mem, fill, true);
          else if (int_target) ok &= check_int_target(t, hw, mem, fill, true);
          else ok &= check_gate_rf(t, hw, mem, fill, true);
          if (!task_limit) ok &= m.gpr == hw.gpr && m.seg == hw.seg;
          ok ? passed++ : failed++;
          continue;
        }
        if (pae && observations) {
          const auto &p = pae_cases[index - 1];
          ok &= check_pae(p, t, hw, mem, fill, true);
          if (t.vector != (__builtin_cpu_is("amd") ? p.zen : p.xeon)) {
            ok ? passed++ : failed++;
            continue;
          }
        }
        check_env(hw, hardware_writes, "hardware");
        if (t.vector == 3 && m.ip == HANDLERS + 3 * 16 + 1 && hw.ip == m.ip) {
          m.gpr[0] &= ~t.undefined_eax;
          hw.gpr[0] &= ~t.undefined_eax;
        }
        bool same = m.gpr == hw.gpr && m.ip == hw.ip && m.flags == hw.flags &&
                    m.seg == hw.seg && m.cr2 == hw.cr2;
        if (t.nmi && m.nmi != hw.nmi) {
          fprintf(stderr, "%s: NMI blocked=%d/%d pending=%d/%d\n", t.name.c_str(),
                  m.nmi.blocked, hw.nmi.blocked, m.nmi.pending, hw.nmi.pending);
          same = false;
        }
        if (t.xcr0) {
          if (m.simd.mxcsr != hw.simd.mxcsr) {
            fprintf(stderr, "%s: mxcsr=%x/%x\n", t.name.c_str(), m.simd.mxcsr, hw.simd.mxcsr);
            same = false;
          }
          int bytes = t.xcr0 & 64 ? 64 : t.xcr0 & 4 ? 32 : 16;
          for (int i = 0; i < 8; i++) {
            if ((t.xcr0 & 0x20) && m.simd.k[i] != hw.simd.k[i]) {
              fprintf(stderr, "%s: k%d=%lx/%lx\n", t.name.c_str(), i, m.simd.k[i], hw.simd.k[i]);
              same = false;
            }
            auto &a = m.simd.zmm[i];
            auto &b = hw.simd.zmm[i];
            for (int j = 0; j < bytes; j++) {
              if (a[j] == b[j]) continue;
              fprintf(stderr, "%s: zmm%d[%d]=%02x/%02x\n", t.name.c_str(), i, j, a[j], b[j]);
              same = false;
              break;
            }
          }
        }
        if (t.x87) {
          // As in FXSAVE, the abridged tag bits index physical registers,
          // whereas each 80-bit value is stored in ST(i) order.
          const auto &a = m.fpu;
          const auto &b = hw.fpu;
          if (a.fcw != b.fcw || a.fsw != b.fsw || a.ftwx != b.ftwx) {
            fprintf(stderr, "%s: FCW=%04x/%04x FSW=%04x/%04x FTW=%02x/%02x\n",
                    t.name.c_str(), a.fcw, b.fcw, a.fsw, b.fsw, a.ftwx, b.ftwx);
            same = false;
          }
          for (int i = 0; i < 8; i++) {
            int phys = ((a.fsw >> 11) + i) & 7;
            if ((a.ftwx & (1 << phys)) && memcmp(a.fpr[i], b.fpr[i], 10)) {
              fprintf(stderr, "%s: ST(%d) mismatch\n", t.name.c_str(), i);
              same = false;
            }
          }
        }
        if (int_target && m.mem[GDT + 53] != hw.mem[GDT + 53]) {
          fprintf(stderr, "%s: CS access byte model=%02x hardware=%02x\n",
                  t.name.c_str(), m.mem[GDT + 53], hw.mem[GDT + 53]);
          same = false;
        }
        if (t.check_descriptor_accessed) {
          for (u32 addr : {GDT + 13, GDT + 21}) {
            if (!(m.mem[addr] & 1) || m.mem[addr] != hw.mem[addr]) {
              fprintf(stderr, "%s: descriptor[%x] model=%02x hardware=%02x\n",
                      t.name.c_str(), addr, m.mem[addr], hw.mem[addr]);
              same = false;
            }
          }
        }
        // Ignore page-table A/D bits and descriptor-cache accessed bits.
        // Everything the test or exception handler can write is compared.
        // Include the monitor's own exception frames below its IRET.
        const u32 start = t.nmi ? ENTRY_SP - 64 : ENTRY_SP;
        if (memcmp(m.mem.data() + start, hw.mem.data() + start, MEM_SIZE - start)) {
          auto [a, b] = std::mismatch(m.mem.begin() + start, m.mem.end(), hw.mem.begin() + start);
          fprintf(stderr, "%s: memory[%x] model=%02x hardware=%02x\n",
                  t.name.c_str(), unsigned(a - m.mem.begin()), *a, *b);
          same = false;
        }
        if (!same) {
          fprintf(stderr, "%s: ip=%x/%x flags=%x/%x cr2=%x/%x (model/hardware)\n",
                  t.name.c_str(), m.ip, hw.ip, m.flags, hw.flags, m.cr2, hw.cr2);
          for (int i = 0; i < 8; i++)
            if (m.gpr[i] != hw.gpr[i])
              fprintf(stderr, "  gpr[%d]=%x/%x\n", i, m.gpr[i], hw.gpr[i]);
          for (int i = 0; i < 6; i++)
            if (m.seg[i] != hw.seg[i])
              fprintf(stderr, "  seg[%d]=%x/%x\n", i, m.seg[i], hw.seg[i]);
          for (int i = 0; i < 10; i++) {
            u32 a, b;
            memcpy(&a, m.mem.data() + monitor_stack_addr(t, m) + i * 4, 4);
            memcpy(&b, hw.mem.data() + monitor_stack_addr(t, hw) + i * 4, 4);
            fprintf(stderr, "  frame[%d]=%x/%x\n", i, a, b);
          }
        }
        ok &= same;
      }
      printf("%s %s [fill=%s]\n", ok ? "PASS" : "FAIL", t.name.c_str(), fill ? "ones" : "zeros");
      ok ? passed++ : failed++;
    }
  }
  printf("vm86: %u passed, %u failed\n", passed, failed);
  return failed != 0;
}
