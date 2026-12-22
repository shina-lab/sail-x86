// x86-64 — Memory Interface
//
// Two-layer memory model following the sail-riscv pattern:
//   read_mem/write_mem (virtual) → translate_addr → phys_read/phys_write
//
// When paging is disabled (CR0.PG=0, user-mode emulation), translate_addr
// returns the address unchanged, so all existing instruction code works
// without modification.
//
// Physical memory primitives (phys_read_acc, phys_write_acc, phys_read,
// phys_write) and the address translation function (translate_addr) are
// defined in paging.sail, which is compiled before this file.  Every
// physical access is an event of Sail's concurrency interface
// (mem_interface.sail).

// Forward declarations so that the read_mem/write_mem overloads are
// available to all functions in this file (including stack operations).
// Size parameter 'n is in bits.
val read_mem_linear : forall 'n, 'n > 0. (implicit('n), qword, PTAccess) -> bits('n)
val read_mem_data : forall 'n, 'n > 0. (implicit('n), qword) -> bits('n)
val read_mem_implicit : forall 'n, 'n > 0. (implicit('n), qword) -> bits('n)
val write_mem_linear : forall 'n, 'n > 0. (implicit('n), qword, bits('n)) -> unit
val read_mem_ref : forall 'n, 'n > 0. (implicit('n), MemRef) -> bits('n)
val write_mem_ref : forall 'n, 'n > 0. (implicit('n), MemRef, bits('n)) -> unit

overload read_mem = {read_mem_data, read_mem_ref}
overload write_mem = {write_mem_linear, write_mem_ref}

// Records that an access matches breakpoint n: a hit in pending_dbp when
// Ln or Gn enables it, otherwise a match in open_dbp.  LENn = 10b is eight
// bytes in long mode: "Breakpoint conditions for 8-byte memory read/writes
// are supported in all modes" (SDM Vol.3B §20.2.6 p.20-7), "8 byte ...
// (Long mode only; otherwise undefined.)" (APM Vol.2 §13.1.1.4 p.397).
// Outside long mode such a breakpoint matches only within the eight bytes,
// and whether it hits is undefined.
val note_breakpoint_match : (range(0, 3), bool) -> unit
function note_breakpoint_match(n, len8) = {
  let long_mode : bool = cur_mode == LongMode | cur_mode == CompatibilityMode;
  if DR7[2 * n] == bitone | DR7[2 * n + 1] == bitone then {
    if ~(len8) | long_mode | (undefined : bool) then pending_dbp[n] = bitone
  } else open_dbp[n] = bitone
}

// Data breakpoints (SDM Vol.3B §20.2.5, §20.3.1.2): an access matches DRn
// when R/Wn is 01 (writes) or 11 (reads and writes) and any byte of the
// access lies in the LENn-byte range at DRn, whose low address bits LENn
// masks (1, 2, 8 and 4 bytes for 00, 01, 10 and 11). Descriptor
// accesses by selector instructions also trigger data traps. Hits
// accumulate in pending_dbp for the trap that step() raises after the
// instruction.
val note_data_access : (qword, int, bool) -> unit
function note_data_access(lin, nbytes, is_write) = {
  foreach (n from 0 to 3) {
    let rw : bits(2) = DR7[(17 + 4 * n) .. (16 + 4 * n)];
    let len_field : bits(2) = DR7[(19 + 4 * n) .. (18 + 4 * n)];
    let len : range(1, 8) = match len_field {
      0b00 => 1, 0b01 => 2, 0b10 => 8, _ => 4
    };
    let dr : qword = match n { 0 => DR0, 1 => DR1, 2 => DR2, _ => DR3 };
    let base : int = unsigned(dr & ~(to_bits(64, len - 1)));
    let applies : bool = (rw == 0b01 & is_write) | rw == 0b11;
    if applies & unsigned(lin) < base + len & base < unsigned(lin) + nbytes then
      note_breakpoint_match(n, len_field == 0b10)
  }
}

// I/O breakpoints (SDM Vol.3B §20.2.4, §20.2.5): with CR4.DE set, R/Wn = 10
// makes DRn an I/O breakpoint; the port address is zero-extended and
// compared with the LENn-byte range at DRn like a data breakpoint.  Hits
// join pending_dbp.  Without CR4.DE the encoding is undefined and ignored.
val note_io_access : (word, int) -> unit
function note_io_access(port, nbytes) = {
  if CR4[3] == bitone then {
    foreach (n from 0 to 3) {
      let rw : bits(2) = DR7[(17 + 4 * n) .. (16 + 4 * n)];
      let len_field : bits(2) = DR7[(19 + 4 * n) .. (18 + 4 * n)];
      let len : range(1, 8) = match len_field {
        0b00 => 1, 0b01 => 2, 0b10 => 8, _ => 4
      };
      let dr : qword = match n { 0 => DR0, 1 => DR1, 2 => DR2, _ => DR3 };
      let base : int = unsigned(dr & ~(to_bits(64, len - 1)));
      let p : int = unsigned(port);
      if rw == 0b10 & p < base + len & base < p + nbytes then
        note_breakpoint_match(n, len_field == 0b10)
    }
  }
}

// Validate every page of a page-crossing access before any piece of it is
// accessed. SDM Vol.3A §§7.5–7.6 and Interrupt 14: #PF preserves the
// faulting instruction for restart; CR2 identifies its failing linear
// address. In particular, an instruction fetch must not consume bytes from
// a failed translation, and checking all pages avoids partial MOV stores.
val check_crossing_pages : (qword, int, PTAccess) -> unit
function check_crossing_pages(addr, nbytes, access) = {
  let _ = translate_addr(addr, access);
  // Walk the following page starts while they lie inside the access.
  // (Bitvector arithmetic: the official type checker cannot bound an
  // integer offset converted with to_bits here.)
  var page : qword = (addr & 0xFFFFFFFFFFFFF000) + 0x0000000000001000;
  while unsigned(page - addr) < nbytes do {
    let _ = translate_addr(page, access);
    page = page + 0x0000000000001000
  }
}

// The access kind of a linear access (mem_interface.sail).
val linear_acc : PTAccess -> x86_mem_acc
function linear_acc(access) = match access {
  PT_Execute => acc_ifetch,
  PT_Implicit => acc_implicit,
  PT_ImplicitWrite => acc_implicit,
  _ => acc_data(),
}

// Whether an access of nbytes at linear address addr is one memory event.
// It must lie within one page, as its pages need not be contiguous.  A
// data access must moreover be single-copy atomic, "guaranteed to be
// carried out atomically" (SDM Vol.3A §10.1.1): a byte, and (P6 family
// on) any 16-, 32- or 64-bit access that fits within a cache line; a
// 16-byte access aligned on 16 bytes on processors that support AVX
// ("Processors that enumerate support for Intel AVX ... guarantee that the
// 16-byte memory operations performed by the following instructions will
// always be carried out atomically", the aligned SSE/AVX moves and
// CMPXCHG16B; the model makes every aligned 16-byte access atomic); and
// a locked access, which "the processor ... treats as an atomic
// operation" even across cache lines (§10.1.2.2, split locks).  "An x87
// instruction or an SSE instruction that accesses data larger than a
// quadword may be implemented using multiple memory accesses" (§10.1.1),
// and an access that crosses a cache line is not atomic either; those
// are split into their naturally aligned pieces of at most eight bytes
// (split_access_piece), each of which is atomic.  Instruction fetches and
// implicit accesses keep one event per page.
val single_event_access : (qword, int, x86_mem_acc) -> bool
function single_event_access(addr, nbytes, acc) = {
  let in_page : bool = unsigned(addr[11..0]) + nbytes <= 4096;
  if ~(in_page) then false
  else if acc.access_type != AT_data | acc.locked then true
  else if nbytes <= 8 then unsigned(addr[5..0]) + nbytes <= 64
  else nbytes == 16 & addr[3..0] == 0x0
}

// The size in bytes of the piece of a split access that starts at addr
// with remaining bytes still to access: the largest of 8, 4, 2 and 1 that
// addr is aligned to and that fits in remaining.  Aligned pieces of at
// most eight bytes never cross a cache line or a page.
val split_access_piece : (qword, int) -> {1, 2, 4, 8}
function split_access_piece(addr, remaining) =
  if addr[2..0] == 0b000 & remaining >= 8 then 8
  else if addr[1..0] == 0b00 & remaining >= 4 then 4
  else if addr[0] == bitzero & remaining >= 2 then 2
  else 1

// Read 'n bits at linear address addr as a sequence of pieces.
val read_mem_split : forall 'n, 'n > 0. (implicit('n), qword, PTAccess) -> bits('n)
function read_mem_split(n, addr, access) = {
  let acc = linear_acc(access);
  let 'nbytes = n / 8;
  assert('nbytes > 0 & 8 * 'nbytes == 'n, "memory accesses are whole bytes");
  var bytes : vector('nbytes, bits(8)) = vector_init(nbytes, 0x00);
  var off : int = 0;
  while off < nbytes do {
    let a : qword = add_bits_int(addr, off);
    let size = split_access_piece(a, nbytes - off);
    let pa = translate_addr(a, access);
    let v : qword = match size {
      1 => sail_zero_extend(phys_read_acc(8, acc, pa), 64),
      2 => sail_zero_extend(phys_read_acc(16, acc, pa), 64),
      4 => sail_zero_extend(phys_read_acc(32, acc, pa), 64),
      8 => phys_read_acc(64, acc, pa),
    };
    foreach (i from 0 to (size - 1)) {
      let k : int = off + i;
      assert(0 <= k & k < nbytes);
      bytes[k] = v[(8 * i + 7) .. (8 * i)]
    };
    off = off + size
  };
  from_bytes_le(bytes)
}

// Write 'n bits at linear address addr as a sequence of pieces.
val write_mem_split : forall 'n, 'n > 0. (implicit('n), qword, bits('n)) -> unit
function write_mem_split(n, addr, data) = {
  let acc = acc_data();
  let 'nbytes = n / 8;
  assert('nbytes > 0 & 8 * 'nbytes == 'n, "memory accesses are whole bytes");
  let bytes : vector('nbytes, bits(8)) = to_bytes_le(nbytes, data);
  var off : int = 0;
  while off < nbytes do {
    let a : qword = add_bits_int(addr, off);
    let size = split_access_piece(a, nbytes - off);
    var v : qword = zeros();
    foreach (i from 0 to (size - 1)) {
      let k : int = off + i;
      assert(0 <= k & k < nbytes);
      v[(8 * i + 7) .. (8 * i)] = bytes[k]
    };
    let pa = translate_addr(a, PT_Write);
    match size {
      1 => phys_write_acc(8, acc, pa, v[7..0]),
      2 => phys_write_acc(16, acc, pa, v[15..0]),
      4 => phys_write_acc(32, acc, pa, v[31..0]),
      8 => phys_write_acc(64, acc, pa, v),
    };
    off = off + size
  }
}

// Read 'n bits from memory at the given linear address: one memory event
// when single_event_access allows, otherwise its atomic pieces.
function read_mem_linear(n, addr, access) = {
  if access == PT_Read then note_data_access(addr, n / 8, false);
  let acc = linear_acc(access);
  if single_event_access(addr, n / 8, acc) then {
    let paddr = translate_addr(addr, access);
    phys_read_acc(n, acc, paddr)
  } else {
    check_crossing_pages(addr, n / 8, access);
    read_mem_split(n, addr, access)
  }
}

// Data-read wrapper: read_mem_linear with PT_Read access.
function read_mem_data(n, addr) = read_mem_linear(addr, PT_Read)

// Implicit-read wrapper for descriptor-table accesses (GDT/LDT/IDT/TSS).
// SDM Vol.3A §4.6: these reads the CPU itself performs always execute
// at supervisor regardless of the current CPL and bypass the U/S page
// check, so user-mode instructions (e.g. `MOV GS, sel` at CPL=3) can
// load a descriptor out of a kernel-mapped GDT without a #PF.
function read_mem_implicit(n, addr) = read_mem_linear(addr, PT_Implicit)

// Write 'n bits to memory at the given linear address.
// Same splitting as read_mem_linear.
function write_mem_linear(n, addr, data) = {
  note_data_access(addr, n / 8, true);
  let acc = acc_data();
  if single_event_access(addr, n / 8, acc) then {
    let paddr = translate_addr(addr, PT_Write);
    phys_write_acc(n, acc, paddr, data)
  } else {
    check_crossing_pages(addr, n / 8, PT_Write);
    write_mem_split(n, addr, data)
  }
}

// Stack operations.
// In long mode, uses RSP directly (SS base is 0).
// In non-long mode, linear address = SS base + ESP/SP (SDM Vol.3A §3.4).
// Stack pointer width depends on SS.B: if SS.B=1 then ESP (32-bit),
// if SS.B=0 then SP (16-bit). In long mode, always RSP (64-bit).

// Stack address size: 64 in long mode, 32 if SS.B=1, 16 if SS.B=0.
val stack_addr_size : unit -> {16, 32, 64}
function stack_addr_size() =
  if cur_mode == LongMode then 64
  else if SegCache[SS].seg_db == 0b1 then 32
  else 16

// Stack addresses never use the pending RIP-relative ModRM displacement.
// Apply the same canonical range check as for an explicit SS operand.
val check_seg_limit : (segreg_idx, qword, int) -> unit
val check_canonical_range : (segreg_idx, qword, int) -> unit
val stack_linear : (qword, int) -> qword
function stack_linear(offset, size) = {
  let linear = get_seg_base(SS) + offset;
  if cur_mode == LongMode then {
    check_canonical_range(SS, linear, size);
    linear
  } else {
    check_seg_limit(SS, offset, size);
    zero_extend(linear[31..0])
  }
}

// Stack push helper: decrement SP by the slot size in bytes, write
// the value at the new SP, then commit the SP update — all as a
// single logical operation.  Because SP is written only after the
// store succeeds, a fault during write_mem leaves SP unchanged.
//
// In non-64-bit modes with SS.B=0, SP is 16-bit and wraps at 0xFFFF.
// Without wrapping, SP=2 minus 4 would produce linear address SS.base-2,
// which is below the segment — wrong.  It should wrap to SS.base+0xFFFE.
val push_slot : forall 'n, 8 <= 'n & 'n <= 512. (implicit('n), int, bits('n)) -> unit
function push_slot(n, size, v) = {
  let sas = stack_addr_size();
  let new_sp = v(sas, RSP) - size;
  write_mem(stack_linear(zero_extend(new_sp), n / 8), v);
  v(RSP) = new_sp
}

val push : forall 'n, 8 <= 'n & 'n <= 512. (implicit('n), bits('n)) -> unit
function push(n, v) = push_slot(n, n / 8, v)

// Stack pop helper: read 'n bits from SP, then advance SP — again
// as a single logical operation.
val pop_slot : forall 'n, 8 <= 'n & 'n <= 512. (implicit('n), int) -> bits('n)
function pop_slot(n, size) = {
  let sas = stack_addr_size();
  let sp = v(sas, RSP);
  let x : bits('n) = read_mem(stack_linear(zero_extend(sp), n / 8));
  v(RSP) = sp + size;
  x
}

val pop : forall 'n, 8 <= 'n & 'n <= 512. (implicit('n)) -> bits('n)
function pop(n) = pop_slot(n, n / 8)

// A segment selector can occupy only part of a stack slot. SDM
// Vol.2B p.4-522 permits a word store for a dword PUSH. At a page
// or segment boundary Emerald Rapids also reads only a word for
// POP Sreg of any width. Zen 4 accesses the full slot on both.
val pop_selector : {16, 32, 64} -> word
function pop_selector(os) =
  if vendor == Vendor_Intel then pop_slot(16, os / 8)
  else pop(os)[15..0]

val push_segreg : ({16, 32, 64}, segreg_idx) -> unit
function push_segreg(os, idx) = {
  let sel = read_segreg(idx);
  match os {
    16 => push(16, sel),
    32 => if vendor == Vendor_Intel then push_slot(16, 4, sel) else push(32, zero_extend(sel)),
    64 => push(64, zero_extend(sel)),
  }
}

// =========================================================================
// Segment register loading
// =========================================================================

// The TI bit selects the cached LDT or GDT (SDM Vol.3A sections 3.4.2,
// 3.5.1; LLDT caches the LDT descriptor, not its constituent descriptors).
val descriptor_address : word -> qword
function descriptor_address(sel) =
  (if sel[2] == 0b1 then LDTR_base else GDTR_base) + zero_extend(sel & 0xFFF8)

val descriptor_bytes_in_bounds : (word, {8, 16}) -> bool
function descriptor_bytes_in_bounds(sel, size) = {
  let limit : dword = if sel[2] == 0b1 then LDTR_limit else zero_extend(GDTR_limit);
  (sel[2] == 0b0 | LDTR_valid) & unsigned(sel & 0xFFF8) + size - 1 <= unsigned(limit)
}

val descriptor_in_bounds : word -> bool
function descriptor_in_bounds(sel) = descriptor_bytes_in_bounds(sel, 8)

// Load a segment register with a selector, updating both the visible
// selector and the hidden descriptor cache (SDM Vol.3A §3.4.5).
// In real mode: base = selector << 4; limit and attributes are NOT changed.
//   This preserves "unreal mode" / "big real mode" behavior where a segment
//   retains its large limit from a prior protected-mode descriptor load.
//   (SDM Vol.3A §3.4.5: "Every segment register has a 'visible' part and
//    a 'hidden' part... in real-address mode, only the base is updated.")
// In protected/compat mode: read 8-byte descriptor from GDT/LDT.
// In long mode: just store the selector (FS/GS base set via MSR).
// Virtual-8086 segment loads ignore descriptor tables, including selectors
// whose low bits look like an RPL or TI. All six caches describe writable
// 64-KByte segments at selector * 16 with DPL 3 (SDM Vol.3B §23.2).
val load_vm86_segment : (segreg_idx, word) -> unit
function load_vm86_segment(idx, selector) = {
  write_segreg(idx, selector);
  SegCache[idx] = {default_seg_desc_cache() with
    seg_base = zero_extend(selector) << 4, seg_dpl = 3}
}

// Loading or querying a selector reads one or two eight-byte entries
// as supervisor. A data breakpoint can match any byte of either entry.
val read_descriptor_entry : qword -> qword
function read_descriptor_entry(addr) = {
  note_data_access(addr, 8, false);
  read_mem_implicit(addr)
}

// Setting accessed or busy changes only the access byte: a locked
// read-modify-write that sets the given bits in it (SDM Vol.3A §10.1.2.1).
// For a write breakpoint, Zen 4 reports that byte and Emerald Rapids
// reports the entire low entry. Check write permission before changing
// the cache.
val write_descriptor_access : (qword, byte) -> unit
function write_descriptor_access(addr, set_bits) = {
  let paddr = translate_addr(addr + 5, PT_ImplicitWrite);
  if vendor == Vendor_AMD then note_data_access(addr + 5, 1, true)
  else note_data_access(addr, 8, true);
  phys_set_bits_locked(acc_implicit, paddr, set_bits)
}

// SDM Vol.3A 3.4.5.1: every load of a code/data selector sets A in
// its descriptor. This is an implicit supervisor write, subject to WP;
// do it before committing the visible selector or hidden cache
// (write_descriptor_access).
val access_segment_descriptor : (word, SegDescCache) -> SegDescCache
function access_segment_descriptor(selector, desc) = {
  if selector[15..2] != zeros() & desc.seg_s == 0b1 & desc.seg_type[0] == 0b0 then {
    write_descriptor_access(descriptor_address(selector), 0x01);
    {desc with seg_type = desc.seg_type | 0x1}
  } else desc
}

// A null selector in DS, ES, FS, GS or SS makes the segment unusable
// (seg_present = 0, check_seg_access): the processor reads no descriptor
// (SDM Vol.2B MOV: "IF segment selector is NULL THEN SegmentRegister :=
// segment selector; (* Segment is marked as not usable *)").  Intel
// processors clear the base, AMD ones before NullSelectorClearsBase
// (CPUID 8000_0021H:EAX[6]) keep it (cpu_null_selector_keeps_base), which
// shows in FS and GS in 64-bit mode.
val null_segment : segreg_idx -> unit
function null_segment(idx) = {
  let old = SegCache[idx];
  SegCache[idx] = {old with seg_present = 0b0,
                            seg_base = if cpu_null_selector_keeps_base then old.seg_base
                                       else zeros()}
}

val load_segment_register : (segreg_idx, word) -> unit
function load_segment_register(idx, selector) = {
  // Do memory reads (GDT lookup) before writing the segment register,
  // so that a fault during the GDT read leaves the segment unchanged.
  match cur_mode {
    Virtual8086Mode => load_vm86_segment(idx, selector),
    RealMode => {
      write_segreg(idx, selector);
      SegCache[idx].seg_base = zero_extend(selector) << 4
    },
    _ => if idx != CS & selector[15..2] == zeros() then {
      write_segreg(idx, selector);
      null_segment(idx)
    } else {
      // SDM §3.4.4: In all modes (including 64-bit), segment loads read the
      // GDT/LDT and populate the hidden descriptor cache. For DS/ES/SS in
      // 64-bit mode, the cached values are ignored during address calculation
      // (handled by get_seg_base). For FS/GS, the 32-bit base is loaded
      // (upper bits cleared); WRMSR can then set the full 64-bit base.
      if selector[2] == 0b1 & ~(LDTR_valid) then
        throw Fault(EXN_GP, zero_extend(selector & 0xFFFC));
      let desc_addr = descriptor_address(selector);
      // Implicit supervisor access: the CPU's own GDT/LDT reads bypass
      // U/S so a CPL=3 `MOV GS, sel` can load a descriptor out of a
      // kernel-mapped GDT.
      let desc_lo : dword = read_mem_implicit(desc_addr);
      let desc_hi : dword = read_mem_implicit(desc_addr + 4);
      let desc = access_segment_descriptor(selector, parse_seg_descriptor(desc_lo, desc_hi));
      write_segreg(idx, selector);
      SegCache[idx] = desc
    },
  }
}

// Error code of a fault attributed to a segment selector (SDM Vol.3A §7.13,
// Figure 7-7): the selector's index and TI bit; bits 1:0 are the IDT and
// EXT flags, both clear for a selector referenced by an instruction.
val selector_error_code : word -> dword
function selector_error_code(selector) = zero_extend(selector & 0xFFFC)

// =========================================================================
// Segment limit checking (SDM Vol.3A §6.3)
// =========================================================================

// Check that an access at the given offset with the given size is within
// the segment limit. Raises #GP(0) for non-SS segments, #SS(0) for SS.
// Only checks in non-long mode; 64-bit mode disables limit checking for
// CS/DS/ES/SS (SDM Vol.3A §6.3.1).
// For expand-up segments: offset + size - 1 <= effective_limit.
// For expand-down data segments: limit < offset, and the last byte must
// not exceed FFFFH (B=0) or FFFFFFFFH (B=1), per SDM Vol.3A section 6.3.
// A cache operation can address execute-only code. A data read
// requires readable code, and every store (including the read of a
// read-modify-write instruction) requires writable data. Apply these
// checks before paging (SDM Vol. 3A §6.3, APM Vol. 2 §4.5).
enum SegAccess = { Seg_Address, Seg_Read, Seg_Write }

val check_seg_access : (segreg_idx, qword, int, SegAccess) -> unit
function check_seg_access(seg, offset, access_size, access) = {
  if cur_mode != LongMode then {
    let desc = SegCache[seg];
    let limit : dword = desc.seg_limit;
    let expand_down = desc.seg_s == 0b1 & desc.seg_type[3..2] == 0b01;
    let last = unsigned(offset) + access_size - 1;
    // Written with a plain boolean variable and an integer bound: the
    // official type checker cannot unify the refinement types of the
    // two branches otherwise, and 0xFFFFFFFF/0xFFFF differ in width.
    var invalid : bool = false;
    if expand_down then {
      let upper : int = if desc.seg_db == 0b1 then 4294967295 else 65535;
      invalid = unsigned(offset) <= unsigned(limit) | last > upper
    } else {
      invalid = last > unsigned(limit)
    };
    let protected_seg = cur_mode == ProtectedMode | cur_mode == CompatibilityMode;
    let code = desc.seg_type[3] == bitone;
    let rw = desc.seg_type[1] == bitone;
    let denied = desc.seg_present == bitzero | desc.seg_s == bitzero
               | (access == Seg_Write & (code | ~(rw)))
               | (access == Seg_Read & code & ~(rw));
    if invalid | (protected_seg & denied) then {
      if seg == SS then throw Fault(EXN_SS, 0x00000000)
      else throw Fault(EXN_GP, 0x00000000)
    }
  }
}

function check_seg_limit(seg, offset, access_size) =
  check_seg_access(seg, offset, access_size, Seg_Address)

// =========================================================================
// Segment-aware memory access (SDM Vol.3A §3.4)
//
// Translates a logical address (segment, offset) to a linear address:
//   1. Check offset against segment limit (§6.3)
//   2. Linear address = segment base + offset
// Then passes the linear address through paging (translate_addr).
// =========================================================================

// A linear address is canonical when bits 63:N repeat bit N-1, with N = 48
// under 4-level paging and 57 under 5-level paging (SDM Vol.1 §3.3.7.1,
// Vol.3A §4.5).
val is_canonical_linear : qword -> bool
function is_canonical_linear(addr) =
  if CR4[12] == 0b1 then addr[63..56] == zeros() | addr[63..56] == ones()
  else addr[63..47] == zeros() | addr[63..47] == ones()

// Every byte must be canonical before paging (SDM Vol.1 §3.3.7.1).
// Check both ends. Alignment checks pass zero and need only the base.
function check_canonical_range(seg, linear, access_size) = {
  if ~(is_canonical_linear(linear)) |
     (access_size > 1 & ~(is_canonical_linear(linear + (access_size - 1)))) then {
    if seg == SS then raise_SS0() else raise_GP0()
  }
}

// RIP-relative addresses use the final decode_pos. With 67h truncate
// the sum to 32 bits and zero-extend it before adding a segment base
// (SDM Vol. 2A §2.2.1.6, APM Vol. 1 §2.2.5.2).
val rip_relative_offset : unit -> qword
function rip_relative_offset() = (decode_pos + rip_rel_disp) & rip_rel_mask

val fixup_addr : qword -> qword
function fixup_addr(addr) =
  if rip_rel_pending then rip_relative_offset()
  else addr

// Translate a logical address and check the bytes of one data access.
// For a masked operand, add the element offset after the RIP-relative
// fixup so that it is included even when the base is relative to RIP.
//
// Linear address width (SDM Vol.1 §3.3.3):
//   Long mode:        64-bit canonical linear addresses.
//   Compatibility:    32-bit linear address space — (seg_base + offset)
//                     is computed mod 2^32.  This matters for FS/GS
//                     accesses with negative 32-bit displacements:
//                     glibc's 32-bit TLS code reads %gs:-44 expecting
//                     the 32-bit wrap (GS.base + 0xFFFFFFD4 =
//                     GS.base-44 mod 2^32).  Without the truncation the
//                     64-bit sum overflows past 4GB into unmapped
//                     territory and every TLS load #PFs.
//   Real/protected:   32-bit linear — same truncation.
val seg_linear_at : (MemRef, int, int, SegAccess) -> qword
function seg_linear_at(m, byte_offset, access_size, access) = {
  let base = fixup_addr(m.addr);
  let offset = base + byte_offset;
  check_seg_access(m.seg, offset, access_size, access);
  let linear : qword = offset + get_seg_base(m.seg);
  if cur_mode == LongMode then {
    check_canonical_range(m.seg, linear, access_size);
    linear
  } else {
    zero_extend(linear[31..0])
  }
}

val seg_linear : (MemRef, int) -> qword
function seg_linear(m, access_size) = seg_linear_at(m, 0, access_size, Seg_Read)

val seg_linear_write : (MemRef, int) -> qword
function seg_linear_write(m, access_size) = seg_linear_at(m, 0, access_size, Seg_Write)

// Segmented memory read/write via MemRef (n is in bits; seg_linear takes bytes).
function read_mem_ref(n, m) = read_mem_linear(seg_linear(m, n / 8), PT_Read)
function write_mem_ref(n, m, v) = write_mem_linear(seg_linear_write(m, n / 8), v)

// The second bound of BOUND and the selector of a far pointer have
// separate offsets. Wrap before adding the segment base. A single
// field crossing the segment limit can still fault.
val next_mem_field : (MemRef, address_size, int) -> MemRef
function next_mem_field(m, asz, bytes) = {
  let next : qword = m.addr + bytes;
  {m with addr = zero_extend(next[asz - 1 .. 0])}
}

// The width of the offset in the far pointer of far CALL, JMP and LxS at
// operand size os.  With REX.W the manuals give the encoding different
// meanings, so the model follows the vendor register (regs.sail): "REX.W
// FF /3 CALL m16:64" and "REX.W FF /5 JMP m16:64" (SDM Vol.2A CALL, JMP),
// where "If the operand-size is 32 or 64 bits, the operand is a 32-bit
// offset followed by a 16-bit selector" (APM Vol.3 CALL (Far) p.139; JMP
// (Far) p.210, "a 16-bit selector followed by a 32-bit offset").  The
// operand size still sets the width of the pushes. For LFS/LGS/LSS
// the APM (Vol.3 p.216) omits m16:64. With REX.W Zen 4 loads m16:32
// into a 32-bit GPR and the specified segment. Emerald Rapids uses
// m16:64 as in SDM Vol.2A p.3-540.
val far_pointer_offset_size : {16, 32, 64} -> {16, 32, 64}
function far_pointer_offset_size(os) = if os == 64 & vendor == Vendor_AMD then 32 else os

// Read a far pointer (selector:offset) from memory.
// Memory layout: [offset (os bits)][selector (16 bits)].
// Returns (zero-extended offset, selector).
val read_far_pointer : forall 'os, 'os in {16, 32, 64}.
  (int('os), address_size, MemRef) -> (qword, word)
function read_far_pointer(os, asz, m) = {
  // Resolve EIP/RIP-relative addressing once. Leaving the fixup
  // pending would discard the selector displacement on the second read.
  let first = {m with addr = fixup_addr(m.addr)};
  rip_rel_pending = false;
  let offset : bits('os) = read_mem(first);
  let selector : word = read_mem(next_mem_field(first, asz, os / 8));
  (zero_extend(offset), selector)
}

// RETF and IRET use two slots per far pointer. Both CPUs access the selector
// first (observable in CR2 when both slots fault). Intel reads only
// its low word, AMD reads the whole slot. The slot address wraps at
// the stack address size independently of the operand size.
val pop_far_pointer : forall 'os, 'os in {16, 32, 64}. int('os) -> (qword, word)
function pop_far_pointer(os) = {
  let sas = stack_addr_size();
  let sp = v(sas, RSP);
  let selector_sp : qword = zero_extend(sp + os / 8);
  let selector : word = if vendor == Vendor_Intel then
    read_mem(stack_linear(selector_sp, 2))
  else {
    let slot : bits('os) = read_mem(stack_linear(selector_sp, os / 8));
    slot[15..0]
  };
  let offset : bits('os) = read_mem(stack_linear(zero_extend(sp), os / 8));
  v(RSP) = sp + os / 4;
  (zero_extend(offset), selector)
}

// Both hosts read FLAGS, CS and IP in that order, observable in CR2
// when more than one slot faults. Wrap each address at the stack size.
val pop_iret_frame : forall 'os, 'os in {16, 32, 64}. int('os) -> (qword, word, qword)
function pop_iret_frame(os) = {
  let sas = stack_addr_size();
  let flags_sp : qword = zero_extend(v(sas, RSP) + os / 4);
  let flags : bits('os) = read_mem(stack_linear(flags_sp, os / 8));
  let (ip, cs) = pop_far_pointer(os);
  v(RSP) = v(sas, RSP) + os / 8;
  (ip, cs, zero_extend(flags))
}

// =========================================================================
// Protected-mode far transfer helpers (SDM Vol.2A JMP/CALL — Protected Mode)
// =========================================================================

// Read a segment descriptor from the GDT or cached LDT.
// Returns the parsed descriptor cache entry.
// Raises #GP(selector) if the selector index is beyond the table limit.
val read_descriptor : word -> SegDescCache
function read_descriptor(selector) = {
  // Descriptor must fit within the table limit (offset + 7 <= limit)
  if ~(descriptor_in_bounds(selector)) then {
    throw Fault(EXN_GP, selector_error_code(selector))
  };
  // Implicit supervisor access (SDM Vol.3A §4.6): descriptor-table reads
  // bypass U/S regardless of CPL.
  let raw = read_descriptor_entry(descriptor_address(selector));
  parse_seg_descriptor(raw[31..0], raw[63..32])
}

// A null selector does not refer to GDT entry zero. Mark the cache
// unusable even at offset zero, which would fit a zero limit. The base
// is kept or cleared as in null_segment.
val load_null_segment : (segreg_idx, word) -> unit
function load_null_segment(idx, selector) = {
  let old_base = SegCache[idx].seg_base;
  write_segreg(idx, selector);
  SegCache[idx] = {default_seg_desc_cache() with seg_present = bitzero, seg_limit = zeros(),
                   seg_base = if cpu_null_selector_keeps_base then old_base else zeros()}
}

// Load SS, DS, ES, FS or GS on behalf of MOV Sreg, POP Sreg and the LxS
// instructions, with the checks of the SDM's Operation sections (Vol.2B
// MOV, "Loading a segment register while in protected mode results in
// special checks and actions"; Vol.2B POP; Vol.2A LDS/LES/LFS/LGS/LSS):
//   SS: null selector -> #GP(0); index beyond the table limit, RPL != CPL,
//       not a writable data segment, or DPL != CPL -> #GP(selector);
//       not present -> #SS(selector). In 64-bit mode a null SS loads
//       below CPL 3. Intel also requires RPL = CPL (SDM Vol.2B MOV,
//       p.4-31). AMD accepts any RPL here (APM Vol.2 §4.5.1, Vol.3
//       MOV p.242). Checked with selectors 0 through 3 at CPL 0.
//   DS/ES/FS/GS with a non-null selector: index beyond the table limit,
//       neither a data nor a readable code segment, or a data or
//       nonconforming code segment with RPL > DPL or CPL > DPL
//       -> #GP(selector); not present -> #NP(selector).
//   DS/ES/FS/GS with a null selector: loaded without checks.
// Real mode loads the base from the selector.  CS is never loaded here:
// far transfers have their own checks.
val load_data_segment_register : (segreg_idx, word) -> unit
function load_data_segment_register(idx, selector) = {
  if cur_mode == RealMode | cur_mode == Virtual8086Mode then load_segment_register(idx, selector)
  else {
    let rpl : range(0, 3) = unsigned(selector[1..0]);
    let null_selector : bool = selector[15..2] == zeros();
    if idx == SS then {
      if null_selector then {
        if cur_mode == LongMode & cur_cpl < 3 & (vendor == Vendor_AMD | rpl == cur_cpl) then
          load_null_segment(idx, selector)
        else
          raise_GP0()
      } else {
        let desc = read_descriptor(selector);
        let writable_data : bool = desc.seg_s == 0b1 & desc.seg_type[3] == 0b0
                                 & desc.seg_type[1] == 0b1;
        if rpl != cur_cpl | ~(writable_data) | desc.seg_dpl != cur_cpl then {
          throw Fault(EXN_GP, selector_error_code(selector))
        };
        if desc.seg_present == 0b0 then {
          throw Fault(EXN_SS, selector_error_code(selector))
        };
        load_segment_register(idx, selector)
      }
    } else if null_selector then {
      load_null_segment(idx, selector)
    } else {
      let desc = read_descriptor(selector);
      let data : bool = desc.seg_type[3] == 0b0;
      let readable_code : bool = desc.seg_type[3] == 0b1 & desc.seg_type[1] == 0b1;
      let conforming_code : bool = desc.seg_type[3] == 0b1 & desc.seg_type[2] == 0b1;
      if desc.seg_s == 0b0 | ~(data | readable_code) then {
        throw Fault(EXN_GP, selector_error_code(selector))
      };
      if ~(conforming_code) & (rpl > desc.seg_dpl | cur_cpl > desc.seg_dpl) then {
        throw Fault(EXN_GP, selector_error_code(selector))
      };
      if desc.seg_present == 0b0 then {
        throw Fault(EXN_NP, selector_error_code(selector))
      };
      load_segment_register(idx, selector)
    }
  }
}

// Far CALL and JMP read the selected descriptor once. Keep its raw
// bits because a gate encodes the destination in place of base/limit.
val read_far_descriptor : word -> (SegDescCache, qword)
function read_far_descriptor(sel) = {
  if sel[15..2] == zeros() then raise_GP0();
  let addr = descriptor_address(sel);
  if ~(descriptor_in_bounds(sel)) |
     (EFER[10] == bitone & (~(is_canonical_linear(addr)) | ~(is_canonical_linear(addr + 7)))) then
    raise_GP(selector_error_code(sel));
  let raw = read_descriptor_entry(addr);
  (parse_seg_descriptor(raw[31..0], raw[63..32]), raw)
}

// SDM Vol. 2A CALL, JMP and INT, TASK-GATE and TASK-STATE-SEGMENT.
// Before a switch, faults belong to the old task. Only available
// 16- and 32-bit TSS descriptors in the GDT are eligible. Limits
// are inclusive (Vol. 3A Figs. 10-2 and 10-10, CR4.CET = 0).
val check_incoming_tss : (word, SegDescCache, dword) -> unit
function check_incoming_tss(sel, desc, ext) = {
  let err = selector_error_code(sel) | ext;
  if sel[2] == bitone | desc.seg_s == bitone |
     (desc.seg_type != 0x1 & desc.seg_type != 0x9) then raise_GP(err);
  if desc.seg_present == bitzero then throw Fault(EXN_NP, err);
  if (desc.seg_type == 0x1 & unsigned(desc.seg_limit) < 43) |
     (desc.seg_type == 0x9 & unsigned(desc.seg_limit) < 103) then throw Fault(EXN_TS, err)
}

// A gate checks privilege on the gate itself. Its target selector
// supplies an index only. Reject TI before reading a descriptor.
val check_task_gate_target : (word, dword) -> unit
function check_task_gate_target(sel, ext) = {
  if sel[15..2] == zeros() | sel[2] == bitone | ~(descriptor_in_bounds(sel)) then
    raise_GP(selector_error_code(sel) | ext);
  check_incoming_tss(sel, read_descriptor(sel), ext)
}

// Direct code targets have different privilege rules from gated transfers.
val validate_far_jmp_cs : (word, SegDescCache, qword) -> unit
function validate_far_jmp_cs(selector, desc, raw) = {
  if desc.seg_s == bitzero then {
    let err = selector_error_code(selector);
    if EFER[10] == bitone | desc.seg_dpl < cur_cpl | desc.seg_dpl < unsigned(selector[1..0]) then
      raise_GP(err);
    if desc.seg_type == 0x5 then {
      if desc.seg_present == bitzero then throw Fault(EXN_NP, err);
      check_task_gate_target(raw[31..16], 0x00000000)
    } else check_incoming_tss(selector, desc, 0x00000000);
    // Saving the old task and installing a new context are still unsupported.
    raise_GP(err)
  };
  // IA-32e code cannot have both L and D set (SDM Vol.2A CALL,
  // CONFORMING-CODE-SEGMENT and NONCONFORMING-CODE-SEGMENT).
  if desc.seg_type[3] == 0b0 | (EFER[10] == bitone & desc.seg_l == bitone & desc.seg_db == bitone) then {
    throw Fault(EXN_GP, selector_error_code(selector))
  };

  let rpl : range(0, 3) = unsigned(selector[1..0]);
  let conforming : bool = desc.seg_type[2] == 0b1;

  if conforming then {
    // Conforming: DPL must be <= CPL
    if desc.seg_dpl > cur_cpl then {
      throw Fault(EXN_GP, selector_error_code(selector))
    }
  } else {
    // Non-conforming: DPL must equal CPL, RPL must be <= CPL
    if desc.seg_dpl != cur_cpl then {
      throw Fault(EXN_GP, selector_error_code(selector))
    };
    if rpl > cur_cpl then {
      throw Fault(EXN_GP, selector_error_code(selector))
    }
  };

  // Segment must be present
  if desc.seg_present == 0b0 then {
    throw Fault(EXN_NP, selector_error_code(selector))
  }
}

// Complete a far transfer in protected mode: load CS from a validated
// descriptor, update execution mode, and set RIP.
// Shared by exec_far_jmp and exec_far_call.
val finish_far_transfer : (SegDescCache, word, qword) -> unit
function finish_far_transfer(desc, selector, offset) = {
  // An m16:64 pointer into compatibility mode uses only the low
  // dword, even for a non-canonical original offset. Both hosts
  // leave the far CALL frame in memory on a target fault.
  let long_target = EFER[10] & desc.seg_l;
  let target : qword = offset & (sign_extend(long_target) | 0x00000000FFFFFFFF);
  if ~(is_canonical_linear(target)) |
     (long_target == bitzero & unsigned(target) > unsigned(desc.seg_limit)) then raise_GP0();
  let desc = access_segment_descriptor(selector, desc);
  let adj_sel : word = (selector & 0xFFFC) | zero_extend(to_bits(2, cur_cpl));
  write_segreg(CS, adj_sel);
  SegCache[CS] = desc;
  if EFER[10] == 0b1 then {
    set_mode(if desc.seg_l == 0b1 then LongMode else CompatibilityMode)
  };
  next_rip = Some(target)
}

// SDM Vol.2A CALL and JMP, CALL-GATE. In IA-32e mode even a
// compatibility caller uses a 16-byte gate and a 64-bit destination.
// Neither the operand offset nor the target selector RPL is used.
val read_call_gate : (word, SegDescCache, qword, bool) -> (word, SegDescCache, qword)
function read_call_gate(sel, desc, gate, call) = {
  let err = selector_error_code(sel);
  let ia32e = EFER[10] == bitone;
  let lo = gate[63..48] @ gate[15..0];
  var dest : qword = if desc.seg_type == 0x4 then zero_extend(gate[15..0]) else zero_extend(lo);
  if ia32e then {
    let addr = descriptor_address(sel) + 8;
    if desc.seg_type != 0xC | ~(descriptor_bytes_in_bounds(sel, 16)) |
       ~(is_canonical_linear(addr)) | ~(is_canonical_linear(addr + 7)) then raise_GP(err);
    let upper = read_descriptor_entry(addr);
    if upper[44..40] != zeros() then raise_GP(err);
    dest = upper[31..0] @ lo
  };
  if desc.seg_dpl < cur_cpl | unsigned(sel[1..0]) > desc.seg_dpl then raise_GP(err);
  if desc.seg_present == bitzero then throw Fault(EXN_NP, err);
  let cs = gate[31..16];
  let (target, _) = read_far_descriptor(cs);
  let target_err = selector_error_code(cs);
  if target.seg_s == bitzero | target.seg_type[3] == bitzero | target.seg_dpl > cur_cpl |
     (~(call) & target.seg_type[2] == bitzero & target.seg_dpl != cur_cpl) |
     (ia32e & (target.seg_l == bitzero | target.seg_db == bitone)) then raise_GP(target_err);
  if target.seg_present == bitzero then throw Fault(EXN_NP, target_err);
  (cs, target, dest)
}

val is_call_gate : SegDescCache -> bool
function is_call_gate(desc) =
  desc.seg_s == bitzero & (desc.seg_type == 0x4 | desc.seg_type == 0xC)

// Execute far JMP: load CS:RIP from selector:offset.
val exec_far_jmp : (word, qword, {16, 32, 64}) -> unit
function exec_far_jmp(selector, offset, os) = match cur_mode {
  m if m == RealMode | m == Virtual8086Mode => {
    if unsigned(offset) > unsigned(SegCache[CS].seg_limit) then raise_GP0();
    load_segment_register(CS, selector);
    next_rip = Some(match os {
      16 => zero_extend(offset[15..0]),
      _  => zero_extend(offset[31..0]),
    })
  },
  _ => {
    let (desc, raw) = read_far_descriptor(selector);
    if is_call_gate(desc) then {
      let (cs, target, dest) = read_call_gate(selector, desc, raw, false);
      finish_far_transfer(target, cs, dest)
    } else {
      validate_far_jmp_cs(selector, desc, raw);
      finish_far_transfer(desc, selector, offset)
    }
  },
}

// Stack selection for a legacy inter-privilege transfer. SDM Vol.2A CALL,
// MORE-PRIVILEGE; Vol.3A section 10.6, Figure 10-10 (16-bit TSS).
val read_privilege_stack : cpl_t -> (qword, word)
function read_privilege_stack(level) = {
  let is32 : bool = TR_type[3] == 0b1;
  let off : qword = to_bits(64, if is32 then level * 8 + 4 else level * 4 + 2);
  let last : int = if is32 then 5 else 3;
  if unsigned(off) + last > unsigned(TR_limit) then
    throw Fault(EXN_TS, selector_error_code(TR));
  if is32 then {
    let sp : dword = read_mem_implicit(TR_base + off);
    let ss : word = read_mem_implicit(TR_base + off + 4);
    (zero_extend(sp), ss)
  } else {
    let sp : word = read_mem_implicit(TR_base + off);
    let ss : word = read_mem_implicit(TR_base + off + 2);
    (zero_extend(sp), ss)
  }
}

val validate_privilege_stack : (word, cpl_t) -> SegDescCache
function validate_privilege_stack(sel, level) = {
  let err = selector_error_code(sel);
  if sel[15..2] == zeros() then throw Fault(EXN_TS, err);
  let desc : SegDescCache = try { read_descriptor(sel) } catch {
    Fault(v, e) => {
      if v == EXN_GP then throw Fault(EXN_TS, err) else throw Fault(v, e);
      exit()
    },
    e => throw e,
  };
  if unsigned(sel[1..0]) != level | desc.seg_dpl != level |
     desc.seg_s == 0b0 | desc.seg_type[3] == 0b1 | desc.seg_type[1] == 0b0 then
    throw Fault(EXN_TS, err);
  if desc.seg_present == 0b0 then throw Fault(EXN_SS, err);
  desc
}

// The writes of write_legacy_frame (a separate function: Lean 4.32's `do`
// elaborator fails on the loops inline in its `try`).  SDM Vol.3A §6.8.5.
// Save SS:SP before copying parameters.  With no parameters this writes
// the ordinary interrupt frame or CALL frame in descending slot order.
val write_legacy_frame_at : (qword, vector(6, dword), range(2, 6), range(0, 31), {16, 32}, cpl_t, cpl_t, {16, 32, 64}, qword) -> unit
function write_legacy_frame_at(addr, frame, count, params, width, level, old_cpl, old_sas, caller_sp) = {
  foreach (i from 0 to count - 3) {
    let slot = count - 1 - i;
    let dest = addr + to_bits(64, (slot + params) * (width / 8));
    write_mem_linear(width, dest, frame[slot][width - 1 .. 0])
  };
  foreach (i from 0 to params - 1) {
    let slot = params - 1 - i;
    let offset = caller_sp + to_bits(64, slot * (width / 8));
    // The old SS still names the caller's stack. Zen 4 already
    // uses the new CPL for paging (APM Vol.3 p.143). Xeon uses
    // the caller's CPL until the read completes.
    cur_cpl = if vendor == Vendor_Intel then old_cpl else level;
    let src = stack_linear(zero_extend(offset[old_sas - 1 .. 0]), width / 8);
    let param = read_mem_data(width, src);
    cur_cpl = level;
    write_mem_linear(width, addr + to_bits(64, (slot + 2) * (width / 8)), param)
  };
  write_mem_linear(width, addr + to_bits(64, width / 8), frame[1][width - 1 .. 0]);
  write_mem_linear(width, addr, frame[0][width - 1 .. 0])
}

// Write a checked legacy transfer frame without changing segment registers.
// Check the segment as a whole, then access each slot in push order.
// A #PF records the first failing push and leaves earlier stores visible.
val write_legacy_frame : (SegDescCache, qword, vector(6, dword), range(2, 6), range(0, 31), {16, 32}, cpl_t, dword) -> qword
function write_legacy_frame(desc, sp, frame, count, params, width, level, err) = {
  let sas : {16, 32} = if desc.seg_db == 0b1 then 32 else 16;
  // An empty stack can start at offset zero. Its first push wraps to
  // the top of the stack address range, as on a VM86 monitor stack.
  let offset = sp[sas - 1 .. 0];
  // Subtract at stack width before widening so zero denotes 2^sas.
  let top : range(1, 4294967296) = unsigned(offset - 1) + 1;
  let size = (count + params) * (width / 8);
  let bottom = top - size;
  let expand_down : bool = desc.seg_type[2] == 0b1;
  if bottom < 0 | (expand_down & bottom <= unsigned(desc.seg_limit)) |
     (~(expand_down) & top - 1 > unsigned(desc.seg_limit)) then throw Fault(EXN_SS, err);
  let addr = desc.seg_base + to_bits(64, bottom);
  let old_cpl = cur_cpl;
  let old_sas = stack_addr_size();
  let caller_sp : qword = v(RSP);
  cur_cpl = level;
  try write_legacy_frame_at(addr, frame, count, params, width, level, old_cpl, old_sas, caller_sp)
  catch { e => { cur_cpl = old_cpl; throw e } };
  cur_cpl = old_cpl;
  to_bits(64, bottom)
}

// Legacy 16/32-bit call gates (SDM Vol.2A CALL, CALL-GATE,
// MORE-PRIVILEGE and SAME-PRIVILEGE). The operand's offset is ignored.
val exec_legacy_call_gate : (word, SegDescCache, qword, qword) -> unit
function exec_legacy_call_gate(target_sel, target, offset, gate) = {
  let width : {16, 32} = if gate[43..40] == 0x4 then 16 else 32;
  let inward : bool = target.seg_type[2] == 0b0 & target.seg_dpl < cur_cpl;
  let level : cpl_t = if inward then target.seg_dpl else cur_cpl;
  let old_sp : qword = zero_extend(v(stack_addr_size(), RSP));
  var stack_desc = SegCache[SS];
  var stack_sel = read_segreg(SS);
  var stack_sp = old_sp;
  let params : range(0, 31) = if inward then unsigned(gate[36..32]) else 0;
  var frame : vector(6, dword) = [
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000
  ];
  frame[0] = decode_pos[31..0];
  frame[1] = zero_extend(read_segreg(CS));
  if inward then {
    let (new_sp, new_ss) = read_privilege_stack(level);
    stack_desc = validate_privilege_stack(new_ss, level);
    stack_sel = new_ss;
    stack_sp = new_sp;
    // The gate width controls the saved slot. SS.B only selects the
    // address width used to fetch the parameters from the old stack.
    frame[2] = v(32, RSP);
    frame[3] = zero_extend(read_segreg(SS))
  };
  let count : {2, 4} = if inward then 4 else 2;
  let new_sp = write_legacy_frame(stack_desc, stack_sp, frame, count, params, width, level,
                                  if inward then selector_error_code(stack_sel) else 0x00000000);
  // Both hosts fault on a bad target offset after writing the frame
  // but before changing the segment registers, stack pointer or CPL.
  if unsigned(offset) > unsigned(target.seg_limit) then raise_GP0();
  let accessed_target = access_segment_descriptor(target_sel, target);
  if inward then {
    let accessed_stack = access_segment_descriptor(stack_sel, stack_desc);
    write_segreg(SS, stack_sel);
    SegCache[SS] = accessed_stack
  };
  let sas = stack_addr_size();
  v(RSP) = new_sp[sas - 1 .. 0];
  cur_cpl = level;
  finish_far_transfer(accessed_target, target_sel, offset)
}

// SDM pp.3-131–134, APM Vol.3 pp.142–143. Use 8-byte slots
// regardless of operand size. Unlike interrupt delivery, a call gate
// neither aligns RSP nor copies parameters from the caller's stack.
val exec_ia32e_call_gate : (word, SegDescCache, qword) -> unit
function exec_ia32e_call_gate(cs, target, dest) = {
  let old_cpl = cur_cpl;
  let old_rsp : qword = v(RSP);
  let inward = target.seg_type[2] == bitzero & target.seg_dpl < old_cpl;
  let level = if inward then target.seg_dpl else old_cpl;
  var top = old_rsp;
  if inward then {
    let off = 4 + 8 * level;
    if off + 7 > unsigned(TR_limit) then throw Fault(EXN_TS, selector_error_code(TR));
    top = read_mem_implicit(TR_base + to_bits(64, off))
  };
  let size : {16, 32} = if inward then 32 else 16;
  let sp = top - size;
  check_canonical_range(SS, sp, size);
  // Both vendors leave the return frame in memory on a noncanonical
  // destination. finish_far_transfer checks it after the writes.
  // Check and write each slot with the destination privilege. A fault
  // must leave the caller's architectural stack and CPL in place.
  cur_cpl = level;
  try {
    if inward then {
      write_mem_linear(64, top - 8, zero_extend(read_segreg(SS)));
      write_mem_linear(64, top - 16, old_rsp)
    };
    write_mem_linear(64, sp + 8, zero_extend(read_segreg(CS)));
    write_mem_linear(64, sp, decode_pos);
    finish_far_transfer(target, cs, dest)
  } catch { e => { cur_cpl = old_cpl; throw e } };
  if inward then {
    write_segreg(SS, to_bits(16, level));
    SegCache[SS] = {default_seg_desc_cache() with seg_dpl = level}
  };
  v(RSP) = sp
}

// The two writes are separately observable. A fault on the first
// reports the address of the CS slot. A fault on the second leaves
// that slot written. In either case step() restores the original SP.
val push_far_return : {16, 32, 64} -> unit
function push_far_return(os) = {
  push(os, zero_extend(read_segreg(CS)));
  push(os, decode_pos[os - 1 .. 0])
}

val exec_far_call : (word, qword, {16, 32, 64}) -> unit
function exec_far_call(selector, offset, os) = match cur_mode {
  m if m == RealMode | m == Virtual8086Mode => {
    push_far_return(os);
    exec_far_jmp(selector, offset, os)
  },
  _ => {
    let (desc, raw) = read_far_descriptor(selector);
    if is_call_gate(desc) then {
      let (cs, target, dest) = read_call_gate(selector, desc, raw, true);
      if EFER[10] == bitone then exec_ia32e_call_gate(cs, target, dest)
      else exec_legacy_call_gate(cs, target, dest, raw)
    } else {
      validate_far_jmp_cs(selector, desc, raw);
      push_far_return(os);
      finish_far_transfer(desc, selector, offset)
    }
  },
}
