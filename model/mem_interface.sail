// x86-64 — Memory Interface to the Concurrency Model
//
// Every access to physical memory leaves the model as an event of Sail's
// concurrency interface (lib/concurrency_interface, version 2):
// sail_mem_read and sail_mem_write for reads and writes, sail_barrier for
// the fence instructions.  A sequential emulator implements the events
// with plain memory (the __read_mem/__write_mem/__mem_barrier externs);
// isla-axiomatic turns them into the events of a candidate execution and
// checks it against a memory model such as x86-TSO
// (verify/litmus/x86tso.cat).
//
// The ordering of the events is not the model's business: the model is
// the per-processor semantics, and which values a read may return is the
// memory model's.  What the model has to say is
//   - which accesses are explicit data accesses, instruction fetches,
//     page-table walks and other implicit accesses (descriptor tables,
//     the TSS, the IVT, VMCS and SMRAM state);
//   - which accesses form a locked read-modify-write (the access kind's
//     locked flag, exposed as an exclusive access so that Isla derives
//     the rmw relation between the read and the write of one instruction);
//   - the granularity at which an access is single-copy atomic
//     (read_mem_linear/write_mem_linear in mem.sail split an access into
//     its atomic pieces, SDM Vol.3A §10.1.1);
//   - where MFENCE, LFENCE and SFENCE are.

$define CONCURRENCY_INTERFACE_V2
$include <concurrency_interface/read_write.sail>
$include <concurrency_interface/barrier.sail>

// Who performs an access.
enum x86_access_type = {
  AT_data,      // an explicit operand of the instruction (including the stack)
  AT_ifetch,    // instruction fetch
  AT_ttw,       // page-table or EPT walk, including the A/D-bit updates
  AT_implicit,  // descriptor tables, TSS, IVT, VMCS, SMRAM and the like
}

// The access kind of a memory event.  locked marks the read and the write
// of a locked read-modify-write: an instruction with a LOCK prefix, or
// XCHG with a memory operand, which is locked whether or not it has one
// (SDM Vol.2B XCHG; Vol.3A §10.1.2.1).  The locked read and write of one
// instruction are atomic: no other processor's write to the location
// comes between them, and the pair is ordered with every earlier and later
// access of the processor (SDM Vol.3A §10.2.2: "Locked instructions have a
// total order", "Reads or writes cannot be reordered with I/O instructions,
// locked instructions, or serializing instructions").
struct x86_mem_acc = {
  access_type : x86_access_type,
  locked : bool,
}

function acc_is_explicit(acc : x86_mem_acc) -> bool = acc.access_type == AT_data
function acc_is_ifetch(acc : x86_mem_acc) -> bool = acc.access_type == AT_ifetch
function acc_is_ttw(acc : x86_mem_acc) -> bool = acc.access_type == AT_ttw
function acc_is_relaxed(acc : x86_mem_acc) -> bool = false
function acc_is_rel_acq_rcpc(acc : x86_mem_acc) -> bool = false
// Every explicit x86 access has release (writes) or acquire (reads)
// strength under TSO.
function acc_is_rel_acq_rcsc(acc : x86_mem_acc) -> bool = acc.access_type == AT_data
function acc_is_standalone(acc : x86_mem_acc) -> bool = ~(acc.locked)
function acc_is_exclusive(acc : x86_mem_acc) -> bool = acc.locked
function acc_is_atomic_rmw(acc : x86_mem_acc) -> bool = acc.locked

instantiation sail_mem_read with
  'addr_size = 64,
  'addr_space = unit,
  'mem_acc = x86_mem_acc,
  'CHERI = false,
  'cap_size_log = 0,
  'abort = unit,
  mem_acc_is_explicit = acc_is_explicit,
  mem_acc_is_ifetch = acc_is_ifetch,
  mem_acc_is_ttw = acc_is_ttw,
  mem_acc_is_relaxed = acc_is_relaxed,
  mem_acc_is_rel_acq_rcpc = acc_is_rel_acq_rcpc,
  mem_acc_is_rel_acq_rcsc = acc_is_rel_acq_rcsc,
  mem_acc_is_standalone = acc_is_standalone,
  mem_acc_is_exclusive = acc_is_exclusive,
  mem_acc_is_atomic_rmw = acc_is_atomic_rmw

instantiation sail_mem_write with
  'addr_size = 64,
  'addr_space = unit,
  'mem_acc = x86_mem_acc,
  'CHERI = false,
  'cap_size_log = 0,
  'abort = unit,
  mem_acc_is_explicit = acc_is_explicit,
  mem_acc_is_ifetch = acc_is_ifetch,
  mem_acc_is_ttw = acc_is_ttw,
  mem_acc_is_relaxed = acc_is_relaxed,
  mem_acc_is_rel_acq_rcpc = acc_is_rel_acq_rcpc,
  mem_acc_is_rel_acq_rcsc = acc_is_rel_acq_rcsc,
  mem_acc_is_standalone = acc_is_standalone,
  mem_acc_is_exclusive = acc_is_exclusive,
  mem_acc_is_atomic_rmw = acc_is_atomic_rmw

// MFENCE orders every earlier load and store before every later one (SDM
// Vol.2B MFENCE).  Under TSO only a store followed by a load needs it, as
// every other pair is already ordered.  LFENCE and SFENCE order nothing
// that TSO does not already order among write-back accesses; SFENCE
// matters only for non-temporal and write-combining stores and LFENCE
// only for instruction execution, neither of which the model has.  They
// are still events, so that a memory model can give them meaning.
enum x86_barrier = { Barrier_MFENCE, Barrier_LFENCE, Barrier_SFENCE }

// The barrier event carries the fence kind in a struct, so that a memory
// model can name it (isla-axiomatic's accessors select struct fields and
// tuple elements, not a bare enum).
struct x86_barrier_event = { kind : x86_barrier }

instantiation sail_barrier with 'barrier = x86_barrier_event

// Whether the instruction being executed is a locked read-modify-write.
// step() clears it; decode_execute() sets it from the LOCK prefix and
// XCHG with a memory operand sets it.  An instruction that is not lockable
// raises #UD for its LOCK prefix before it accesses memory, so the flag
// only ever marks the read and the write of a locked instruction's
// destination.
register locked_insn : bool = false

let acc_ifetch   : x86_mem_acc = struct { access_type = AT_ifetch, locked = false }
let acc_ttw      : x86_mem_acc = struct { access_type = AT_ttw, locked = false }
let acc_implicit : x86_mem_acc = struct { access_type = AT_implicit, locked = false }

// The access kind of an explicit data access of the current instruction.
val acc_data : unit -> x86_mem_acc
function acc_data() = struct { access_type = AT_data, locked = locked_insn }

// The emulators implement memory events directly.  The C++ code gets
// whether the access belongs to a locked instruction, so that it can make
// the instruction's read and write one atomic step among host threads, and
// the fence kind, so that it can order host memory.  Going through the
// generic interface would convert every access to and from a vector of
// bytes and decide its kind at run time.
$iftarget c cpp
$define X86_EMULATOR_MEMORY
$endif

$ifdef X86_EMULATOR_MEMORY
val __read_mem : forall 'n, 'n > 0. (bool, qword, int('n)) -> bits('n)
val __write_mem : forall 'n, 'n > 0. (bool, qword, int('n), bits('n)) -> unit
val __mem_barrier : x86_barrier -> unit
$endif

// One read event of 'n bits from physical (host-physical, after EPT)
// memory.  The interface leaves memory aborts to the platform; the model
// has none, so an Err from the platform is a broken invariant.
val mem_read_event : forall 'n, 'n > 0. (implicit('n), x86_mem_acc, qword) -> bits('n)
$ifdef X86_EMULATOR_MEMORY
function mem_read_event(n, acc, addr) = __read_mem(acc.locked, addr, n)
$else
function mem_read_event(n, acc, addr) = {
  let 'nbytes = n / 8;
  assert('nbytes > 0 & 8 * 'nbytes == 'n, "memory accesses are whole bytes");
  let req : Mem_request('nbytes, 0, 64, unit, x86_mem_acc) = struct {
    access_kind = acc,
    address = addr,
    address_space = (),
    size = nbytes,
    num_tag = 0,
  };
  match sail_mem_read(req) {
    Ok((bytes, _)) => from_bytes_le(bytes),
    Err() => {
      assert(false, "memory read aborted");
      sail_zeros(n)
    },
  }
}
$endif

// One write event of 'n bits to physical (host-physical) memory.
val mem_write_event : forall 'n, 'n > 0. (implicit('n), x86_mem_acc, qword, bits('n)) -> unit
$ifdef X86_EMULATOR_MEMORY
function mem_write_event(n, acc, addr, data) = __write_mem(acc.locked, addr, n, data)
$else
function mem_write_event(n, acc, addr, data) = {
  let 'nbytes = n / 8;
  assert('nbytes > 0 & 8 * 'nbytes == 'n, "memory accesses are whole bytes");
  let req : Mem_request('nbytes, 0, 64, unit, x86_mem_acc) = struct {
    access_kind = acc,
    address = addr,
    address_space = (),
    size = nbytes,
    num_tag = 0,
  };
  match sail_mem_write(req, to_bytes_le(nbytes, data), []) {
    Ok() => (),
    Err() => assert(false, "memory write aborted"),
  }
}
$endif

val mem_barrier : x86_barrier -> unit
$ifdef X86_EMULATOR_MEMORY
function mem_barrier(b) = __mem_barrier(b)
$else
function mem_barrier(b) = sail_barrier(struct { kind = b })
$endif
