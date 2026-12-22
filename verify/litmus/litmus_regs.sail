// Registers for the isla-axiomatic litmus harness (splice_litmus.sail).

// Named registers for litmus initial and final states: Isla addresses
// registers by name, and GPR is a vector.
register rax : qword
register rbx : qword
register rcx : qword
register rdx : qword
register rsi : qword
register rdi : qword
register r8 : qword
register r9 : qword
register r10 : qword
register r11 : qword


// Inputs for system-level (VMX) tests, set by the test's init.
register cpl : qword        // CPL, bits 1:0
register cr4 : qword
register cpuid_vmx : qword  // CPUID.01H:ECX.VMX, bit 0
register cs_l : qword       // CS.L, bit 0; 0 selects compatibility mode

// Outputs, written by litmus_finish.
register fault_vec : qword    // vector of the fault that ended the thread, 256 if none
register sflags : qword       // RFLAGS & 0x8D5: 0 VMsucceed, 1 VMfailInvalid, 64 VMfailValid
register vmx_mode : qword     // 0 outside VMX, 1 root, 2 non-root
register vmcs_cur : qword     // current-VMCS pointer, all ones if none
register vmcs_launch : qword
register vm_err : qword       // VM-instruction error
register exit_rsn : qword     // exit reason
