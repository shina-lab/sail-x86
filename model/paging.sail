// x86-64 — 4-Level and 5-Level Paging (Long Mode)
//
// Implements the IA-32e paging mechanism:
//   4-level (default):  Virtual address → PML4 → PDPT → PD → PT → Physical address
//   5-level (CR4.LA57): Virtual address → PML5 → PML4 → PDPT → PD → PT → Physical address
//
// Page table walks use phys_read_acc to avoid recursion through mem_read.
// Follows the sail-riscv pattern: translate_addr() returns physical address
// or throws Fault(EXN_PF, error_code) on failure.

// Apply A20 gate masking: when A20 is disabled, bit 20 of the physical
// address is forced to zero, wrapping the address space at 1MB.
val a20_mask : qword -> qword
function a20_mask(addr) =
  if ~(a20_enabled) & system_mode then addr & 0xFFFFFFFFFFEFFFFF
  else addr

// =========================================================================
// TLBs and paging-structure caches (SDM Vol.3A §4.10, Vol.3C §29.4)
//
// The processor may cache paging-structure entries and translations, use
// a cached one instead of the entry in memory until it is invalidated,
// and fill its caches at any time, also speculatively.  The model keeps
// every entry that may still be cached in `ptc`: each walk may begin at
// any usable cached entry, and each entry read from memory may be cached.
// Both choices are nondeterministic (`undefined`; never in the C
// emulator, whose own software TLB is flushed more than hardware's), and
// ptc_speculate (fetch_execute.sail) fills the caches from walks at
// arbitrary addresses.  Entries are removed only where the SDM requires
// the processor to invalidate them, so the model allows every staleness
// that hardware may show.
//
// Linear entries (linear and combined mappings) are tagged with the VPID,
// the PCID and, when made with EPT active, the EP4TA; EPT entries
// (guest-physical mappings) with the EP4TA.  An entry at level L holds the
// paging-structure entry itself and the access rights combined over the
// levels above it: a non-leaf entry continues the walk at level L - 1, a
// leaf entry is a TLB entry.
// =========================================================================

enum PTCKind = { PTC_Paging32, PTC_PAE, PTC_Paging4, PTC_Paging5, PTC_EPT }

struct ptc_entry = {
  ptc_kind : PTCKind,
  ptc_vpid : bits(16),
  ptc_pcid : bits(12),
  ptc_combined : bool,     // linear entry made with EPT active
  ptc_ep4ta : qword,
  ptc_level : range(0, 4),
  ptc_mask : qword,        // the address bits the entry translates
  ptc_addr : qword,        // address & ptc_mask
  ptc_entry : qword,       // with the accessed (and dirty) flags it got
  ptc_rights : qword,      // rights of the levels above (combine_rights)
  ptc_leaf : bool,
  ptc_global : bool,
}

register ptc : list(ptc_entry) = [||]
// Set while ptc_speculate walks: its faults change no state.
register ptc_speculating : bool = false
// Testing aid: always cache and always use the cache.
register ptc_always : bool = false

val ptc_choose : unit -> bool
function ptc_choose() = {
  let b : bool = undefined;
  b | ptc_always
}

val ptc_cur_vpid : unit -> bits(16)
function ptc_cur_vpid() =
  if in_vmx_non_root & vmcs.primary_proc_controls[31] == 0b1
     & vmcs.secondary_proc_controls[5] == 0b1
  then vmcs.vpid else zeros()

val ptc_cur_pcid : unit -> bits(12)
function ptc_cur_pcid() = if CR4[17] == 0b1 then CR3[11..0] else zeros()

val ptc_cur_ep4ta : unit -> qword
function ptc_cur_ep4ta() = vmcs.ept_pointer & 0x000FFFFFFFFFF000

// Whether a walk of `kind` for `addr` may use entry e.  A write never uses
// a leaf entry without the dirty flag: it walks to set the flag.  A leaf
// is a translation of its own and remains usable in another linear paging
// mode.
val ptc_usable : (ptc_entry, PTCKind, qword, bool) -> bool
function ptc_usable(e, kind, addr, write) = {
  let context : bool =
    if kind == PTC_EPT then
      e.ptc_kind == PTC_EPT & e.ptc_ep4ta == ptc_cur_ep4ta()
    else
      e.ptc_kind != PTC_EPT & (e.ptc_kind == kind | e.ptc_leaf)
      & e.ptc_vpid == ptc_cur_vpid()
      & e.ptc_combined == ept_active
      & (~(ept_active) | e.ptc_ep4ta == ptc_cur_ep4ta())
      & (e.ptc_global | e.ptc_pcid == ptc_cur_pcid());
  context & (addr & e.ptc_mask) == e.ptc_addr
    & (~(write & e.ptc_leaf) | e.ptc_entry[6] == 0b1)
}

val ptc_find : (list(ptc_entry), PTCKind, qword, bool, bool) -> option(ptc_entry)
function ptc_find(l, kind, addr, write, leaf) = match l {
  [||] => None(),
  e :: rest =>
    if e.ptc_leaf == leaf & ptc_usable(e, kind, addr, write) & ptc_choose() then Some(e)
    else ptc_find(rest, kind, addr, write, leaf),
}

// The cached entry, if any, at which a walk begins: any usable one.  (The
// leaves come first only for ptc_always.)
val ptc_start : (PTCKind, qword, bool) -> option(ptc_entry)
function ptc_start(kind, addr, write) = match ptc_find(ptc, kind, addr, write, true) {
  Some(e) => Some(e),
  None() => ptc_find(ptc, kind, addr, write, false),
}

// Maybe cache an entry read by a walk.
val ptc_fill : (PTCKind, range(0, 4), qword, qword, qword, qword, bool) -> unit
function ptc_fill(kind, level, mask, addr, entry, rights, leaf) =
  if ptc_choose() then {
    let lin : bool = kind != PTC_EPT;
    let e : ptc_entry = struct {
      ptc_kind = kind,
      ptc_vpid = if lin then ptc_cur_vpid() else zeros(),
      ptc_pcid = if lin then ptc_cur_pcid() else zeros(),
      ptc_combined = lin & ept_active,
      ptc_ep4ta = if ept_active | ~(lin) then ptc_cur_ep4ta() else zeros(),
      ptc_level = level,
      ptc_mask = mask,
      ptc_addr = addr,
      ptc_entry = entry,
      ptc_rights = rights,
      ptc_leaf = leaf,
      ptc_global = lin & leaf & entry[8] == 0b1 & CR4[7] == 0b1,
    };
    ptc = e :: ptc
  }

// A selection of cached entries to invalidate.  Global entries are
// selected only with sel_globals, and then whatever their PCID.
struct ptc_sel = {
  sel_ept : bool,               // EPT entries, else linear ones
  sel_vpid : option(bits(16)),
  sel_not_vpid0 : bool,
  sel_pcid : option(bits(12)),
  sel_globals : bool,
  sel_combined : option(bool),
  sel_ep4ta : option(qword),
  sel_addr : option(qword),     // entries used to translate the address
  sel_leaf : option(bool),
}

val ptc_selected : (ptc_sel, ptc_entry) -> bool
function ptc_selected(s, e) = {
  let vpid_ok : bool = match s.sel_vpid { Some(v) => e.ptc_vpid == v, None() => true };
  let pcid_ok : bool =
    if e.ptc_global then s.sel_globals
    else match s.sel_pcid { Some(p) => e.ptc_pcid == p, None() => true };
  let combined_ok : bool = match s.sel_combined { Some(c) => e.ptc_combined == c, None() => true };
  let ep4ta_ok : bool = match s.sel_ep4ta { Some(x) => e.ptc_ep4ta == x, None() => true };
  let addr_ok : bool = match s.sel_addr { Some(a) => (a & e.ptc_mask) == e.ptc_addr, None() => true };
  let leaf_ok : bool = match s.sel_leaf { Some(b) => e.ptc_leaf == b, None() => true };
  (e.ptc_kind == PTC_EPT) == s.sel_ept & vpid_ok
    & (~(s.sel_not_vpid0) | e.ptc_vpid != zeros())
    & pcid_ok & combined_ok & ep4ta_ok & addr_ok & leaf_ok
}

val ptc_remove : (ptc_sel, list(ptc_entry)) -> list(ptc_entry)
function ptc_remove(s, l) = match l {
  [||] => [||],
  e :: rest =>
    if ptc_selected(s, e) then ptc_remove(s, rest) else e :: ptc_remove(s, rest),
}

val ptc_invalidate : ptc_sel -> unit
function ptc_invalidate(s) = ptc = ptc_remove(s, ptc)

// All linear and combined entries.
val ptc_sel_all : unit -> ptc_sel
function ptc_sel_all() = struct {
  sel_ept = false,
  sel_vpid = None(),
  sel_not_vpid0 = false,
  sel_pcid = None(),
  sel_globals = true,
  sel_combined = None(),
  sel_ep4ta = None(),
  sel_addr = None(),
  sel_leaf = None(),
}

// All EPT entries.
val ptc_sel_ept : unit -> ptc_sel
function ptc_sel_ept() = { ptc_sel_all() with sel_ept = true }

// The linear entries of the current context: the current VPID and, with
// EPT active, the combined ones of the current EP4TA (all PCIDs, global
// entries included).
val ptc_sel_linear : unit -> ptc_sel
function ptc_sel_linear() = {
  let ep4ta : option(qword) = if ept_active then Some(ptc_cur_ep4ta()) else None();
  { ptc_sel_all() with
    sel_vpid = Some(ptc_cur_vpid()),
    sel_combined = Some(ept_active),
    sel_ep4ta = ep4ta }
}

// MOV to CR3: the non-global entries of a PCID.
val ptc_invalidate_pcid : bits(12) -> unit
function ptc_invalidate_pcid(pcid) =
  ptc_invalidate({ ptc_sel_linear() with sel_pcid = Some(pcid), sel_globals = false })

// VMX transitions without VPIDs invalidate VPID 0 (SDM Vol.3C §29.4.3.3).
val ptc_vmx_transition : unit -> unit
function ptc_vmx_transition() =
  if ~(vmcs.primary_proc_controls[31] == 0b1 & vmcs.secondary_proc_controls[5] == 0b1)
  then ptc_invalidate({ ptc_sel_all() with sel_vpid = Some(0x0000) })

// =========================================================================
// EPT (Extended Page Tables) Translation — SDM Vol.3C §29.3
//
// When in VMX non-root with EPT enabled (secondary proc controls bit 1),
// guest-physical addresses go through a second translation layer:
//   Guest Physical Address (GPA) → EPT walk → Host Physical Address (HPA)
//
// The EPT page table format mirrors the standard 4-level paging:
//   EPT PML4 → EPT PDPT → EPT PD → EPT PT
// Entries use R/W/X permission bits (bits 2:0) instead of P/R-W/U-S.
// The EPT root pointer is in vmcs.ept_pointer[51:12].
// =========================================================================

// Check if EPT is active (fast path: just read the cached register).
// ept_active is declared in regs.sail, set by vm_entry/complete_vm_exit.
val ept_enabled : unit -> bool
function ept_enabled() = ept_active

// Build EPT violation exit qualification.  Bits 5:3 are the AND of the
// read, write and execute permissions of the EPT entries used.
val ept_violation_qual : (PTAccess, bits(3)) -> qword
function ept_violation_qual(access, rwx) = {
  var qual : qword = zeros();
  // Descriptor reads and writes retain their access direction at EPT.
  if access == PT_Read | access == PT_Implicit then qual[0] = 0b1;
  if (access == PT_Write | access == PT_ImplicitWrite) then qual[1] = 0b1;
  if access == PT_Execute then qual[2] = 0b1;
  qual[5..3] = rwx;
  qual
}

// EPT violation: invalidates the cached EPT entries used to translate the
// guest-physical address (SDM Vol.3C §29.4.3.1).
val ept_violation : forall ('a : Type). (qword, qword) -> 'a
function ept_violation(gpa, qual) = {
  if ~(ptc_speculating) then
    ptc_invalidate({ ptc_sel_ept() with
                     sel_ep4ta = Some(ptc_cur_ep4ta()), sel_addr = Some(gpa) });
  vmcs.guest_physical_address = gpa;
  vmcs.exit_instr_length = 0x00000000;
  throw VMExit(VMEXIT_EPT_VIOLATION, qual);
  exit()
}

// EPT misconfiguration: invalidates like an EPT violation (SDM Vol.3C
// §29.4.3.1).  The exit qualification is not defined.
val ept_misconfig : forall ('a : Type). qword -> 'a
function ept_misconfig(gpa) = {
  if ~(ptc_speculating) then
    ptc_invalidate({ ptc_sel_ept() with
                     sel_ep4ta = Some(ptc_cur_ep4ta()), sel_addr = Some(gpa) });
  vmcs.guest_physical_address = gpa;
  vmcs.exit_instr_length = 0x00000000;
  let qual : qword = undefined;
  throw VMExit(VMEXIT_EPT_MISCONFIG, qual);
  exit()
}

// A present EPT entry at `level` that is misconfigured (SDM Vol.3C
// §29.3.3.1, Tables 29-1 to 29-6): write without read; a bit set in
// 51:MAXPHYADDR; bits 7:3 of an entry that references another table;
// memory type 2, 3 or 7 in a leaf; bits 29:12 of a 1-GByte and bits 20:12
// of a 2-MByte page.
val ept_misconfigured : (range(0, 4), qword) -> bool
function ept_misconfigured(level, epte) = {
  let m : range(36, 52) = sizeof(MAXPHYADDR);
  let leaf : bool = level == 0 | ((level == 1 | level == 2) & epte[7] == 0b1);
  let mt : bits(3) = epte[5..3];
  (epte[1] == 0b1 & epte[0] == 0b0)
  | (epte & sail_shiftleft(ones() : qword, m) & 0x000FFFFFFFFFFFFF) != zeros()
  | (~(leaf) & epte[7..3] != 0b00000)
  | (leaf & (mt == 0b010 | mt == 0b011 | mt == 0b111))
  | (level == 2 & leaf & (epte & 0x000000003FFFF000) != zeros())
  | (level == 1 & leaf & (epte & 0x00000000001FF000) != zeros())
}

// Walk the EPT page table hierarchy from `level` (3 = PML4).  Reads the
// entries with mem_read_event directly (not phys_read), as phys_read calls
// ept_translate.  `rwx` holds the permissions of the levels above; a walk
// that begins at a cached entry passes it as `cached`.
// On violation, throws VMExit(VMEXIT_EPT_VIOLATION, qualification).
val ept_walk : (qword, PTAccess, qword, range(0, 4), bits(3), option(ptc_entry)) -> qword
function ept_walk(gpa, access, table_base, level, rwx, cached) = {
  let shift : range(12, 48) = 12 + 9 * level;
  let fresh : bool = match cached { Some(_) => false, None() => true };
  let epte : qword = match cached {
    Some(e) => e.ptc_entry,
    None() => mem_read_event(64, acc_ttw,
                table_base + (((gpa >> shift) & 0x00000000000001FF) << 3)),
  };
  let rights : bits(3) = rwx & epte[2..0];

  // R/W/X (bits 2:0) all zero: entry not present
  if epte[2..0] == 0b000 then ept_violation(gpa, ept_violation_qual(access, rights));
  // A cached entry was checked when it was filled.
  if fresh & ept_misconfigured(level, epte) then ept_misconfig(gpa);

  // Leaf: level 0, or a large page (PS = bit 7) at level 1 or 2
  let is_leaf : bool = level == 0 | ((level == 1 | level == 2) & epte[7] == 0b1);
  let mask : qword = ones() << shift;
  if fresh then ptc_fill(PTC_EPT, level, mask, gpa & mask, epte, zero_extend(rwx), is_leaf);

  if is_leaf then {
    // Implicit (descriptor-table) accesses are reads at the EPT level.
    let denied : bool = match access {
      PT_Read     => rights[0] == 0b0,
      PT_Write    => rights[1] == 0b0,
      PT_Execute  => rights[2] == 0b0,
      PT_Implicit => rights[0] == 0b0,
      PT_ImplicitWrite => rights[1] == 0b0,
    };
    if denied then ept_violation(gpa, ept_violation_qual(access, rights));
    (epte & 0x000FFFFFFFFFF000 & mask) | (gpa & ~(mask))
  } else if level > 0 then {
    ept_walk(gpa, access, epte & 0x000FFFFFFFFFF000, level - 1, rights, None())
  } else {
    // Unreachable: level 0 is always a leaf
    ept_violation(gpa, ept_violation_qual(access, rights))
  }
}
termination_measure ept_walk(_, _, _, level, _, _) = level

// EPT-translate a guest physical address to host physical address.
// Only active when EPT is enabled; otherwise returns gpa unchanged.
val ept_translate : (qword, PTAccess) -> qword
function ept_translate(gpa, access) = {
  if ept_enabled() then {
    match ptc_start(PTC_EPT, gpa, false) {
      Some(e) => ept_walk(gpa, access, zeros(), e.ptc_level, e.ptc_rights[2..0], Some(e)),
      None() => ept_walk(gpa, access, ptc_cur_ep4ta(), 3, 0b111, None()),
    }
  } else {
    gpa
  }
}

// Physical memory access (bypass virtual address translation).
// Used by page table walks and by mem_read/mem_write when paging is off.
// When EPT is active, translates guest-physical to host-physical first.
// Size parameter 'n is in bits.  acc is the access kind of the event
// (mem_interface.sail); phys_read and phys_write are the implicit accesses
// of the processor itself (descriptor tables, TSS, VMCS, SMRAM, ...).
val phys_read_acc : forall 'n, 'n > 0. (implicit('n), x86_mem_acc, qword) -> bits('n)
function phys_read_acc(n, acc, addr) = {
  let pa = a20_mask(addr);
  if ept_active then mem_read_event(n, acc, ept_translate(pa, PT_Read))
  else mem_read_event(n, acc, pa)
}

val phys_write_acc : forall 'n, 'n > 0. (implicit('n), x86_mem_acc, qword, bits('n)) -> unit
function phys_write_acc(n, acc, addr, data) = {
  let pa = a20_mask(addr);
  if ept_active then mem_write_event(n, acc, ept_translate(pa, PT_Write), data)
  else mem_write_event(n, acc, pa, data)
}

// Set flag bits in a paging-structure entry or descriptor: a locked
// read-modify-write that ORs `bits` into the current value.  The processor
// updates the accessed and dirty flags of paging-structure entries, the
// accessed flag of segment descriptors and the busy flag of TSS
// descriptors with locked operations (SDM Vol.3A §10.1.2.1, §4.8), so an
// update by another processor between the read and the write is not lost.
val phys_set_bits_locked : forall 'n, 'n > 0. (x86_mem_acc, qword, bits('n)) -> unit
function phys_set_bits_locked(acc, addr, bits) = {
  let lacc = { acc with locked = true };
  let old : bits('n) = phys_read_acc(lacc, addr);
  phys_write_acc(lacc, addr, old | bits)
}

val phys_read : forall 'n, 'n > 0. (implicit('n), qword) -> bits('n)
function phys_read(n, addr) = phys_read_acc(n, acc_implicit, addr)

val phys_write : forall 'n, 'n > 0. (implicit('n), qword, bits('n)) -> unit
function phys_write(n, addr, data) = phys_write_acc(n, acc_implicit, addr, data)

// Implicit accesses to host-physical memory, which bypass EPT even in VMX
// non-root operation: the VMX structures the VMCS points to, such as the
// I/O and MSR bitmaps and the VM-exit MSR areas (SDM Vol.3C §25.6.4,
// §25.6.9, §25.7.2; their addresses are physical addresses, not
// guest-physical ones).
val host_phys_read : forall 'n, 'n > 0. (implicit('n), qword) -> bits('n)
function host_phys_read(n, addr) = mem_read_event(n, acc_implicit, a20_mask(addr))

val host_phys_write : forall 'n, 'n > 0. (implicit('n), qword, bits('n)) -> unit
function host_phys_write(n, addr, data) = mem_write_event(n, acc_implicit, a20_mask(addr), data)

// Build a #PF error code from access type and fault cause.
val mk_pf_error : (PTAccess, bool, bool) -> dword
function mk_pf_error(access, present, reserved) = {
  var ec : dword = 0x00000000;
  // Bit 0: P — page was present (permission violation vs not-present)
  ec[0] = bool_to_bit(present);
  // Bit 1: W/R — write access caused the fault
  if (access == PT_Write | access == PT_ImplicitWrite) then ec[1] = 0b1;
  // Bit 2: U/S — user-mode access caused the fault.
  // Implicit (descriptor-table) accesses are supervisor regardless of CPL.
  if cur_cpl == 3 & (access != PT_Implicit & access != PT_ImplicitWrite) then ec[2] = 0b1;
  // Bit 3: RSVD — reserved bit set in PTE
  ec[3] = bool_to_bit(reserved);
  // Bit 4: I/D — instruction fetch caused the fault.  Hardware sets it
  // only when the paging mode can express execute permission: CR4.SMEP=1,
  // or NXE-capable paging (PAE/4-level/5-level, i.e. CR4.PAE=1) with
  // IA32_EFER.NXE=1 (SDM Vol.3A §4.7).
  if access == PT_Execute &
     (CR4[20] == 0b1 | (CR4[5] == 0b1 & EFER[11] == 0b1))
  then ec[4] = 0b1;
  ec
}

// Check permissions on a leaf PTE. Returns true if access is allowed.
val check_pte_permissions : (qword, PTAccess) -> bool
function check_pte_permissions(pte, access) = {
  let rw    = pte[1];  // Read/Write bit
  let us    = pte[2];  // User/Supervisor bit
  let xd    = pte[63]; // Execute-Disable bit (if EFER.NXE=1)

  // Implicit accesses (GDT/LDT/IDT/TSS reads by the CPU itself) always
  // execute at supervisor privilege regardless of CPL, and don't cause
  // an NX fault (they're not instruction fetches).  Writes of this class
  // (e.g. A/D-bit updates, TSS busy-bit set) still respect WP.
  if access == PT_Implicit then true
  else if access == PT_ImplicitWrite then rw == 0b1 | CR0[16] == 0b0
  // User-mode access to supervisor page: always denied
  else if cur_cpl == 3 & us == 0b0 then false
  // Write to read-only page:
  // - In user mode: always denied
  // - In kernel mode: denied if CR0.WP=1, allowed if WP=0
  else if (access == PT_Write | access == PT_ImplicitWrite) & rw == 0b0 then {
    if cur_cpl == 3 then false
    else CR0[16] == 0b0  // WP=0 → allowed, WP=1 → denied
  }
  // Execute from XD page: denied if EFER.NXE=1
  else if access == PT_Execute & xd == 0b1 & EFER[11] == 0b1 then
    false
  else
    true
}

// The accessed flag, and for a write the dirty flag, that a leaf entry
// still needs.
val ad_bits_to_set : forall 'n, 'n >= 7. (bits('n), PTAccess) -> bits('n)
function ad_bits_to_set(pte, access) = {
  var set : bits('n) = zeros();
  if pte[5] == 0b0 then set[5] = 0b1;
  if (access == PT_Write | access == PT_ImplicitWrite) & pte[6] == 0b0 then set[6] = 0b1;
  set
}

// Combine the access-rights bits of a paging-structure entry into those
// accumulated over the higher levels: an access needs R/W and U/S set at
// every level, and XD set at any level disables execution (SDM Vol.3A
// §4.6.1).  Only bits 1, 2 and 63 of the result are meaningful.
val combine_rights : (qword, qword) -> qword
function combine_rights(rights, pte) =
  (rights & (pte | 0xFFFFFFFFFFFFFFF9)) | (pte & 0x8000000000000000)

// Rights before the first level: everything allowed.
let all_rights : qword = 0x0000000000000006

// Raise #PF for a linear address: CR2 receives the address (the previous
// value is kept for a VM exit, which leaves CR2 unchanged).
val page_fault : forall ('a : Type). (qword, dword) -> 'a
function page_fault(linear, err) = {
  // The fault invalidates the cached entries of the current PCID used to
  // translate the address (SDM Vol.3A §4.10.4.1), so that a retry does not
  // fault again on a stale entry.
  if ~(ptc_speculating) then
    ptc_invalidate({ ptc_sel_linear() with
                     sel_pcid = Some(ptc_cur_pcid()), sel_globals = false,
                     sel_addr = Some(linear) });
  pf_prev_cr2 = CR2;
  CR2 = linear;
  throw Fault(EXN_PF, err);
  exit()
}

// =========================================================================
// Linear-address translation (SDM Vol.3A §4.3-§4.5)
//
// One walker for the four paging modes, `kind`:
//   PTC_Paging32: 32-bit paging, CR3 → PD (1024 × 4-byte entries,
//                 linear[31:22]) → PT (linear[21:12]); 4 MB pages with
//                 CR4.PSE and PDE.PS.
//   PTC_PAE:      PAE paging, PDPTE registers (linear[31:30], see
//                 pae_pdpte_for) → PD → PT; 2 MB pages with PDE.PS.  The
//                 PDPTEs carry no access rights and no accessed flag.
//   PTC_Paging4:  PML4 → PDPT → PD → PT, 9 bits per level from linear[47:39];
//   PTC_Paging5:  with PML5 (linear[56:48]) first; 1 GB and 2 MB pages
//                 with PS in a PDPTE or PDE.
// Levels count down to 0 (the PT).  `rights` holds the access rights
// combined over the levels above; a walk that begins at a cached entry
// passes it as `cached` and reads nothing at its level.  Returns the
// physical address or throws Fault(EXN_PF, error_code).
// =========================================================================

// Reserved bits of a present paging-structure entry at `level` (SDM
// Vol.3A §4.3-§4.5, Tables 4-4 to 4-20): a set one is a #PF with RSVD.
//   32-bit paging: in a 4-MByte PDE, bit 21 and the bits of 20:13 above
//     PSE-36's physical-address width, min(MAXPHYADDR, 40).
//   PAE paging: bits 62:MAXPHYADDR; 4-level and 5-level paging: bits
//     51:MAXPHYADDR.  XD (bit 63) without IA32_EFER.NXE.  PS in a PML5E
//     and a PML4E; PS in a PDPTE without 1-GByte pages; bits 29:13 of a
//     1-GByte and bits 20:13 of a 2-MByte page.
val pte_reserved : (PTCKind, range(0, 4), qword) -> bool
function pte_reserved(kind, level, pte) = {
  let m : range(36, 52) = sizeof(MAXPHYADDR);
  if kind == PTC_Paging32 then {
    if level == 1 & pte[7] == 0b1 & CR4[4] == 0b1 then {
      let pse36 : range(17, 21) = if m >= 40 then 21 else m - 19;
      (pte & sail_shiftleft(0x00000000003FE000, pse36 - 13) & 0x00000000003FE000) != zeros()
    } else false
  } else {
    let above : qword = sail_shiftleft(ones() : qword, m)
                        & (if kind == PTC_PAE then 0x7FFFFFFFFFFFFFFF else 0x000FFFFFFFFFFFFF);
    let ps : bool = pte[7] == 0b1;
    (pte & above) != zeros()
    | (pte[63] == 0b1 & EFER[11] == 0b0)
    | (level >= 3 & ps)
    | (level == 2 & ps & (~(has_page1gb) | (pte & 0x000000003FFFE000) != zeros()))
    | (level == 1 & ps & (pte & 0x00000000001FE000) != zeros())
  }
}

// The physical frame of a leaf entry of `kind` at `level`: a 4-MByte page
// takes bits 39:32 of its address from bits 20:13 (PSE-36).
val leaf_frame : (PTCKind, range(0, 4), qword) -> qword
function leaf_frame(kind, level, pte) =
  if kind == PTC_Paging32 then {
    if level == 1 then (pte & 0x00000000FFC00000) | sail_shiftleft(zero_extend(pte[20..13]) : qword, 32)
    else pte & 0x00000000FFFFF000
  } else pte & 0x000FFFFFFFFFF000

val lin_walk : (PTCKind, qword, PTAccess, qword, range(0, 4), qword, option(ptc_entry)) -> qword
function lin_walk(kind, linear, access, table_base, level, rights, cached) = {
  let narrow : bool = kind == PTC_Paging32;
  let shift : range(12, 48) = if narrow & level == 1 then 22 else 12 + 9 * level;
  let fresh : bool = match cached { Some(_) => false, None() => true };
  let pte_addr : qword =
    if narrow then table_base + (((linear >> shift) & 0x00000000000003FF) << 2)
    else table_base + (((linear >> shift) & 0x00000000000001FF) << 3);
  let pte : qword = match cached {
    Some(e) => e.ptc_entry,
    None() =>
      if narrow then { let d : dword = phys_read_acc(acc_ttw, pte_addr); zero_extend(d) }
      else phys_read_acc(acc_ttw, pte_addr),
  };

  if pte[0] == 0b0 then page_fault(linear, mk_pf_error(access, false, false));

  // A cached entry was checked when it was filled.
  if fresh & pte_reserved(kind, level, pte) then
    page_fault(linear, mk_pf_error(access, true, true));

  let is_leaf : bool = match cached {
    Some(e) => e.ptc_leaf,
    None() => level == 0 | (pte[7] == 0b1 & (match kind {
      PTC_Paging32 => level == 1 & CR4[4] == 0b1,
      PTC_PAE => level == 1,
      _ => level <= 2,
    })),
  };
  // A cached leaf may come from another paging mode: use its own geometry.
  let mask : qword = match cached { Some(e) => e.ptc_mask, None() => ones() << shift };

  if is_leaf then {
    if ~(check_pte_permissions(combine_rights(rights, pte), access)) then
      page_fault(linear, mk_pf_error(access, true, false));
    // A cached leaf has the accessed flag, and for a write the dirty flag.
    let set : qword = if fresh then ad_bits_to_set(pte, access) else zeros();
    if set != zeros() then {
      if narrow then phys_set_bits_locked(acc_ttw, pte_addr, set[31..0])
      else phys_set_bits_locked(acc_ttw, pte_addr, set)
    };
    if fresh then ptc_fill(kind, level, mask, linear & mask, pte | set, rights, true);
    let frame : qword = match cached {
      Some(e) => leaf_frame(e.ptc_kind, e.ptc_level, pte),
      None() => leaf_frame(kind, level, pte),
    };
    (frame & mask) | (linear & ~(mask))
  } else if level > 0 then {
    let set : qword = if fresh & pte[5] == 0b0 then 0x0000000000000020 else zeros();
    if set != zeros() then {
      if narrow then phys_set_bits_locked(acc_ttw, pte_addr, set[31..0])
      else phys_set_bits_locked(acc_ttw, pte_addr, set)
    };
    if fresh then ptc_fill(kind, level, mask, linear & mask, pte | set, rights, false);
    let table : qword = if narrow then pte & 0x00000000FFFFF000 else pte & 0x000FFFFFFFFFF000;
    lin_walk(kind, linear, access, table, level - 1, combine_rights(rights, pte), None())
  } else {
    // Unreachable: level 0 is always a leaf
    page_fault(linear, mk_pf_error(access, true, true))
  }
}
termination_measure lin_walk(_, _, _, _, level, _, _) = level

// =========================================================================
// PAE paging: the PDPTE registers (SDM Vol.3A §4.4.1)
//
// PAE paging translates through four PDPTEs (SDM Vol.3A §4.4.1, §5.4.1).
// Intel holds them in registers (pae_pdptes, regs.sail): MOV to CR3, and
// MOV to CR0 or CR4 that modifies CR0.CD, NW or PG, or CR4.PAE, PGE, PSE
// or SMEP, load them from the PDPT at CR3[31:5] when PAE paging is in use
// afterwards; so do VM entry and VM exit (vmx.sail) and RSM.  Modern AMD
// reads and checks a PDPE on demand at each walk (APM Vol.2 §5.5), as
// does the model when pae_pdptes is None.
// =========================================================================

// SDM Vol.3A §5.4.1, Table 5-8 and APM Vol.2 Figure 5-10. NX is
// reserved here even with NXE set. Follow the present-entry rule
// from the main text of §5.4.1 for nonpresent entries.
val pae_invalid_pdpte : qword -> bool
function pae_invalid_pdpte(entry) =
  entry[0] == bitone & (entry[2..1] != 0b00 | entry[8..5] != 0x0 |
                        entry[63..sizeof(MAXPHYADDR)] != zeros())

// All four PDPTEs (PDPTE i in bits 64i+63:64i) are valid.
val pae_pdptes_ok : ymmword -> bool
function pae_pdptes_ok(entries) =
  ~(pae_invalid_pdpte(entries[63..0]) | pae_invalid_pdpte(entries[127..64]) |
    pae_invalid_pdpte(entries[191..128]) | pae_invalid_pdpte(entries[255..192]))

// Intel loads a 32-byte-aligned table on MOV CR and on return
// from SMM to legacy PAE. Only the MOV can raise #GP here.
// Each PDPTE is a paging-structure read of its own.
val read_pae_pdptes : qword -> ymmword
function read_pae_pdptes(cr3) = {
  let base : qword = cr3 & 0x00000000FFFFFFE0;
  let e0 : qword = phys_read_acc(acc_ttw, base);
  let e1 : qword = phys_read_acc(acc_ttw, base + 8);
  let e2 : qword = phys_read_acc(acc_ttw, base + 16);
  let e3 : qword = phys_read_acc(acc_ttw, base + 24);
  e3 @ e2 @ e1 @ e0
}

// Validate the entire candidate before committing either the
// PDPTE registers or the control register.
val load_pae_pdptes : qword -> unit
function load_pae_pdptes(cr3) = {
  let entries = read_pae_pdptes(cr3);
  if ~(pae_pdptes_ok(entries)) then raise_GP0();
  pae_pdptes = Some(entries)
}

// The PDPTE for linear[31:30]: the register, or a read of the PDPT.
val pae_pdpte_for : qword -> qword
function pae_pdpte_for(linear) = match pae_pdptes {
  Some(entries) => (entries >> (unsigned(linear[31..30]) * 64))[63..0],
  None() => phys_read_acc(acc_ttw, (CR3 & 0x00000000FFFFFFE0) + zero_extend(64, linear[31..30] @ 0b000)),
}

// Conversions between the register format and the four VMCS guest-PDPTE
// fields.
val pae_pdptes_of_vector : vector(4, qword) -> ymmword
function pae_pdptes_of_vector(v) = v[3] @ v[2] @ v[1] @ v[0]

val pae_pdptes_to_vector : ymmword -> vector(4, qword)
function pae_pdptes_to_vector(e) = [e[255..192], e[191..128], e[127..64], e[63..0]]

// PAE paging is in use with these CR0, CR4 and IA32_EFER.LMA values.
val pae_paging : (qword, qword, bits(1)) -> bool
function pae_paging(cr0, cr4, lma) = cr0[31] == 0b1 & cr4[5] == 0b1 & lma == 0b0

// A value WRMSR may write to IA32_EFER (SDM Vol.4 Table 2-2, APM Vol.2
// §3.1.7): only SCE (0), LME (8), LMA (10) and NXE (11) are defined on
// both vendors' processors as the model's CPUID describes them, and LME
// may not change while CR0.PG = 1.
val efer_write_ok : qword -> bool
function efer_write_ok(v) =
  (v & 0xFFFFFFFFFFFFF2FE) == zeros() & (CR0[31] == 0b0 | v[8] == EFER[8])

// Write IA32_EFER as WRMSR does: LMA is read-only, so its old value stays.
val efer_write : qword -> unit
function efer_write(v) = {
  var e = v;
  e[10] = EFER[10];
  EFER = e;
  __tlb_flush()
}

// Translate with the paging mode `kind`, from a cached entry or from CR3.
val lin_translate : (PTCKind, qword, PTAccess) -> qword
function lin_translate(kind, linear, access) = {
  let write : bool = access == PT_Write | access == PT_ImplicitWrite;
  match ptc_start(kind, linear, write) {
    Some(e) => lin_walk(kind, linear, access, zeros(), e.ptc_level, e.ptc_rights, Some(e)),
    None() => match kind {
      PTC_Paging5 => lin_walk(kind, linear, access, CR3 & 0x000FFFFFFFFFF000, 4, all_rights, None()),
      PTC_PAE => {
        let pdpte = pae_pdpte_for(linear);
        if pdpte[0] == 0b0 then page_fault(linear, mk_pf_error(access, false, false));
        if pae_invalid_pdpte(pdpte) then page_fault(linear, mk_pf_error(access, true, true));
        lin_walk(kind, linear, access, pdpte & 0x000FFFFFFFFFF000, 1, all_rights, None())
      },
      PTC_Paging32 => lin_walk(kind, linear, access, CR3 & 0x00000000FFFFF000, 1, all_rights, None()),
      _ => lin_walk(kind, linear, access, CR3 & 0x000FFFFFFFFFF000, 3, all_rights, None()),
    },
  }
}

// Software-TLB key: the access kind and whether it is a user-mode access.
// The checks also depend on CR0.WP and EFER.NXE; writes to those flush.
val tlb_key : PTAccess -> bits(4)
function tlb_key(access) = {
  let kind : bits(2) = match access {
    PT_Read => 0b00,
    PT_Write => 0b01,
    PT_Execute => 0b10,
    _ => 0b11,
  };
  let user : bits(1) = if cur_cpl == 3 & access != PT_Implicit then 0b1 else 0b0;
  0b0 @ user @ kind
}

// Top-level address translation.
// Dispatches to the appropriate paging mode based on CR0.PG, EFER.LMA,
// CR4.LA57 and CR4.PAE (SDM Vol.3A §4.1.1).  In IA-32e mode the C
// emulator's software TLB (__tlb_lookup) caches translations in front of
// the model's caches.
val translate_addr : (qword, PTAccess) -> qword
function translate_addr(linear, access) = {
  if CR0[31] == 0b0 then {
    linear  // Paging disabled: linear = physical
  } else if EFER[10] == 0b1 then {
    let key = tlb_key(access);
    match (if access == PT_ImplicitWrite then None() else __tlb_lookup(linear, key)) {
      Some(paddr) => paddr,
      None() => {
        let kind : PTCKind = if CR4[12] == 0b1 then PTC_Paging5 else PTC_Paging4;
        let paddr = lin_translate(kind, linear, access);
        if access != PT_ImplicitWrite then __tlb_insert(linear, paddr, key);
        paddr
      },
    }
  } else if CR4[5] == 0b1 then {
    lin_translate(PTC_PAE, linear, access)
  } else {
    lin_translate(PTC_Paging32, linear, access)
  }
}
