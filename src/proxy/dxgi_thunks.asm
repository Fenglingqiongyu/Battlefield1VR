OPTION CASEMAP:NONE

EXTERN ResolveRealDxgiExports:PROC

EXTERN g_orig_ApplyCompatResolutionQuirking:QWORD
EXTERN g_orig_CompatString:QWORD
EXTERN g_orig_CompatValue:QWORD
EXTERN g_orig_DXGIDumpJournal:QWORD
EXTERN g_orig_PIXBeginCapture:QWORD
EXTERN g_orig_PIXEndCapture:QWORD
EXTERN g_orig_PIXGetCaptureState:QWORD
EXTERN g_orig_SetAppCompatStringPointer:QWORD
EXTERN g_orig_UpdateHMDEmulationStatus:QWORD
EXTERN g_orig_CreateDXGIFactory:QWORD
EXTERN g_orig_CreateDXGIFactory1:QWORD
EXTERN g_orig_CreateDXGIFactory2:QWORD
EXTERN g_orig_DXGID3D10CreateDevice:QWORD
EXTERN g_orig_DXGID3D10CreateLayeredDevice:QWORD
EXTERN g_orig_DXGID3D10GetLayeredDeviceSize:QWORD
EXTERN g_orig_DXGID3D10RegisterLayers:QWORD
EXTERN g_orig_DXGIDeclareAdapterRemovalSupport:QWORD
EXTERN g_orig_DXGIDisableVBlankVirtualization:QWORD
EXTERN g_orig_DXGIGetDebugInterface1:QWORD
EXTERN g_orig_DXGIReportAdapterConfiguration:QWORD

.CODE

; Entry:
;   rax = pointer to target QWORD slot (&g_orig_XXX)
;   rsp = 16k + 8 (exact caller entry stack)
; Preserves rcx, rdx, r8, r9, r10, r11, xmm0..xmm3, and stack arguments.
SlowResolveAndTailJump PROC
    sub     rsp, 0A8h                   ; 168 bytes -> rsp is now 16-byte aligned

    mov     qword ptr [rsp+20h], rax
    mov     qword ptr [rsp+28h], rcx
    mov     qword ptr [rsp+30h], rdx
    mov     qword ptr [rsp+38h], r8
    mov     qword ptr [rsp+40h], r9
    mov     qword ptr [rsp+48h], r10
    mov     qword ptr [rsp+50h], r11
    movdqa  xmmword ptr [rsp+60h], xmm0
    movdqa  xmmword ptr [rsp+70h], xmm1
    movdqa  xmmword ptr [rsp+80h], xmm2
    movdqa  xmmword ptr [rsp+90h], xmm3

    call    ResolveRealDxgiExports

    movdqa  xmm3, xmmword ptr [rsp+90h]
    movdqa  xmm2, xmmword ptr [rsp+80h]
    movdqa  xmm1, xmmword ptr [rsp+70h]
    movdqa  xmm0, xmmword ptr [rsp+60h]
    mov     r11, qword ptr [rsp+50h]
    mov     r10, qword ptr [rsp+48h]
    mov     r9,  qword ptr [rsp+40h]
    mov     r8,  qword ptr [rsp+38h]
    mov     rdx, qword ptr [rsp+30h]
    mov     rcx, qword ptr [rsp+28h]
    mov     rax, qword ptr [rsp+20h]
    mov     rax, qword ptr [rax]

    add     rsp, 0A8h

    test    rax, rax
    jz      short resolve_failed
    jmp     rax

resolve_failed:
    mov     eax, 80004001h              ; E_NOTIMPL
    ret
SlowResolveAndTailJump ENDP

DEFINE_DXGI_THUNK MACRO name
Thunk_&name PROC
    mov     rax, qword ptr [g_orig_&name]
    test    rax, rax
    jnz     short fast_jump
    lea     rax, qword ptr [g_orig_&name]
    jmp     SlowResolveAndTailJump
fast_jump:
    jmp     rax
Thunk_&name ENDP
ENDM

DEFINE_DXGI_THUNK ApplyCompatResolutionQuirking
DEFINE_DXGI_THUNK CompatString
DEFINE_DXGI_THUNK CompatValue
DEFINE_DXGI_THUNK DXGIDumpJournal
DEFINE_DXGI_THUNK PIXBeginCapture
DEFINE_DXGI_THUNK PIXEndCapture
DEFINE_DXGI_THUNK PIXGetCaptureState
DEFINE_DXGI_THUNK SetAppCompatStringPointer
DEFINE_DXGI_THUNK UpdateHMDEmulationStatus
DEFINE_DXGI_THUNK CreateDXGIFactory
DEFINE_DXGI_THUNK CreateDXGIFactory1
DEFINE_DXGI_THUNK CreateDXGIFactory2
DEFINE_DXGI_THUNK DXGID3D10CreateDevice
DEFINE_DXGI_THUNK DXGID3D10CreateLayeredDevice
DEFINE_DXGI_THUNK DXGID3D10GetLayeredDeviceSize
DEFINE_DXGI_THUNK DXGID3D10RegisterLayers
DEFINE_DXGI_THUNK DXGIDeclareAdapterRemovalSupport
DEFINE_DXGI_THUNK DXGIDisableVBlankVirtualization
DEFINE_DXGI_THUNK DXGIGetDebugInterface1
DEFINE_DXGI_THUNK DXGIReportAdapterConfiguration

END
