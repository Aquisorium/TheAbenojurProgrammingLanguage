.intel_syntax noprefix

.extern calloc
.extern malloc
.extern free
.extern memset
.extern memmove
.extern memcpy
.extern append_buffer
.extern memchr
.extern printf
.extern puts
.extern strlen
.extern strstr
.extern aben_native_runtime_state_reset
.extern aben_console_show_text
.extern aben_console_show_number
.extern aben_console_show_bool
.extern aben_console_show_nothing

.section .data,"dw"
.globl aben_rt_argc
aben_rt_argc:
    .quad 0

.globl aben_rt_argv
aben_rt_argv:
    .quad 0

.section .rdata,"dr"
aben_rt_fmt_number:
    .asciz "%lld\n"
aben_rt_yes_text:
    .asciz "yes"
aben_rt_no_text:
    .asciz "no"
aben_rt_nothing_text:
    .asciz "nothing"
aben_rt_empty_text:
    .asciz ""
aben_rt_crlf:
    .asciz "\r\n"
aben_rt_hex_digits:
    .asciz "0123456789abcdef"

.text
.globl aben_runtime_init
aben_runtime_init:
    sub rsp, 40
    mov QWORD PTR [rip + aben_rt_argc], rcx
    mov QWORD PTR [rip + aben_rt_argv], rdx
    call aben_native_runtime_state_reset
    add rsp, 40
    ret

.globl aben_args_count
aben_args_count:
    mov rax, QWORD PTR [rip + aben_rt_argc]
    test rax, rax
    jle aben_args_count_zero
    sub rax, 1
    ret
aben_args_count_zero:
    xor eax, eax
    ret

.globl aben_arg_at
aben_arg_at:
    mov rax, QWORD PTR [rip + aben_rt_argv]
    test rax, rax
    je aben_arg_at_empty
    mov rdx, QWORD PTR [rip + aben_rt_argc]
    sub rdx, 1
    cmp rcx, 0
    jl aben_arg_at_empty
    cmp rcx, rdx
    jge aben_arg_at_empty
    mov rax, QWORD PTR [rax + rcx * 8 + 8]
    ret
aben_arg_at_empty:
    lea rax, [rip + aben_rt_empty_text]
    ret

.globl aben_memory_alloc
aben_memory_alloc:
    test rcx, rcx
    jle aben_memory_alloc_zero
    mov rdx, rcx
    mov ecx, 1
    sub rsp, 40
    call calloc
    add rsp, 40
    ret
aben_memory_alloc_zero:
    xor eax, eax
    ret

.globl aben_memory_free
aben_memory_free:
    test rcx, rcx
    je aben_memory_free_done
    sub rsp, 40
    call free
    add rsp, 40
aben_memory_free_done:
    mov eax, 1
    ret

.globl aben_memory_fill
aben_memory_fill:
    test rcx, rcx
    je aben_memory_fill_fail
    test r8, r8
    jl aben_memory_fill_fail
    sub rsp, 40
    call memset
    add rsp, 40
    mov eax, 1
    ret
aben_memory_fill_fail:
    xor eax, eax
    ret

.globl aben_memory_copy
aben_memory_copy:
    test rcx, rcx
    je aben_memory_copy_fail
    test rdx, rdx
    je aben_memory_copy_fail
    test r8, r8
    jl aben_memory_copy_fail
    sub rsp, 40
    call memmove
    add rsp, 40
    mov eax, 1
    ret
aben_memory_copy_fail:
    xor eax, eax
    ret

.globl aben_memory_read8
aben_memory_read8:
    test rcx, rcx
    je aben_memory_read8_zero
    movzx eax, BYTE PTR [rcx]
    ret
aben_memory_read8_zero:
    xor eax, eax
    ret

.globl aben_memory_write8
aben_memory_write8:
    test rcx, rcx
    je aben_memory_write8_fail
    mov BYTE PTR [rcx], dl
    mov eax, 1
    ret
aben_memory_write8_fail:
    xor eax, eax
    ret

.globl aben_memory_read32
aben_memory_read32:
    test rcx, rcx
    je aben_memory_read32_zero
    mov eax, DWORD PTR [rcx]
    ret
aben_memory_read32_zero:
    xor eax, eax
    ret

.globl aben_memory_write32
aben_memory_write32:
    test rcx, rcx
    je aben_memory_write32_fail
    mov DWORD PTR [rcx], edx
    mov eax, 1
    ret
aben_memory_write32_fail:
    xor eax, eax
    ret

.globl aben_memory_read64
aben_memory_read64:
    test rcx, rcx
    je aben_memory_read64_zero
    mov rax, QWORD PTR [rcx]
    ret
aben_memory_read64_zero:
    xor eax, eax
    ret

.globl aben_memory_write64
aben_memory_write64:
    test rcx, rcx
    je aben_memory_write64_fail
    mov QWORD PTR [rcx], rdx
    mov eax, 1
    ret
aben_memory_write64_fail:
    xor eax, eax
    ret

.globl aben_text_address
aben_text_address:
    test rcx, rcx
    jne aben_text_address_done
    lea rax, [rip + aben_rt_empty_text]
    ret
aben_text_address_done:
    mov rax, rcx
    ret

.globl aben_string_equal
aben_string_equal:
    test rcx, rcx
    je aben_string_equal_zero
    test rdx, rdx
    je aben_string_equal_zero
aben_string_equal_loop:
    mov al, BYTE PTR [rcx]
    mov r8b, BYTE PTR [rdx]
    cmp al, r8b
    jne aben_string_equal_zero
    test al, al
    je aben_string_equal_one
    inc rcx
    inc rdx
    jmp aben_string_equal_loop
aben_string_equal_one:
    mov eax, 1
    ret
aben_string_equal_zero:
    xor eax, eax
    ret

.globl aben_to_text_bool
aben_to_text_bool:
    test rcx, rcx
    je aben_to_text_bool_no
    lea rcx, [rip + aben_rt_yes_text]
    sub rsp, 40
    call duplicate_cstring
    add rsp, 40
    ret
aben_to_text_bool_no:
    lea rcx, [rip + aben_rt_no_text]
    sub rsp, 40
    call duplicate_cstring
    add rsp, 40
    ret

.globl aben_to_text_string
aben_to_text_string:
    test rcx, rcx
    jne aben_to_text_string_dup
    lea rcx, [rip + aben_rt_empty_text]
aben_to_text_string_dup:
    sub rsp, 40
    call duplicate_cstring
    add rsp, 40
    ret

.globl duplicate_cstring
duplicate_cstring:
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    test rbx, rbx
    jne duplicate_cstring_text_ok
    lea rbx, [rip + aben_rt_empty_text]
duplicate_cstring_text_ok:
    mov rcx, rbx
    call strlen
    lea rdi, [rax + 1]
    mov rcx, rdi
    call malloc
    test rax, rax
    jne duplicate_cstring_copy
    xor eax, eax
    jmp duplicate_cstring_done
duplicate_cstring_copy:
    mov rsi, rax
    mov rcx, rsi
    mov rdx, rbx
    mov r8, rdi
    call memcpy
    mov rax, rsi
duplicate_cstring_done:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret

.globl replace_string
replace_string:
    push rbx
    sub rsp, 32
    mov rbx, rcx
    test rbx, rbx
    je replace_string_done
    mov rcx, QWORD PTR [rbx]
    test rcx, rcx
    je replace_string_dup
    call free
replace_string_dup:
    mov rcx, rdx
    test rcx, rcx
    jne replace_string_dup_call
    lea rcx, [rip + aben_rt_empty_text]
replace_string_dup_call:
    call duplicate_cstring
    mov QWORD PTR [rbx], rax
replace_string_done:
    add rsp, 32
    pop rbx
    ret

.globl copy_range
copy_range:
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    mov rsi, rdx
    lea rcx, [rsi + 1]
    call malloc
    test rax, rax
    jne copy_range_copy
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp copy_range_done
copy_range_copy:
    mov rdi, rax
    mov rcx, rdi
    mov rdx, rbx
    mov r8, rsi
    call memcpy
    mov BYTE PTR [rdi + rsi], 0
    mov rax, rdi
copy_range_done:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret

.globl address_to_pointer
address_to_pointer:
    mov rax, rcx
    ret

.globl safe_text_pointer
safe_text_pointer:
    test rcx, rcx
    jne safe_text_pointer_done
    lea rax, [rip + aben_rt_empty_text]
    ret
safe_text_pointer_done:
    mov rax, rcx
    ret

.globl append_number_text
append_number_text:
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 104
    mov rbx, rcx
    mov rax, rdx
    lea r12, [rsp + 96]
    mov rsi, r12
    xor edi, edi
    test rax, rax
    jne append_number_text_nonzero
    dec rsi
    mov BYTE PTR [rsi], '0'
    jmp append_number_text_emit
append_number_text_nonzero:
    test rax, rax
    jge append_number_text_loop
    mov dil, 1
append_number_text_loop:
    mov r10, 10
    cqo
    idiv r10
    test rdx, rdx
    jge append_number_text_remainder_ok
    neg rdx
append_number_text_remainder_ok:
    add dl, '0'
    dec rsi
    mov BYTE PTR [rsi], dl
    test rax, rax
    jne append_number_text_loop
    test edi, edi
    je append_number_text_emit
    dec rsi
    mov BYTE PTR [rsi], '-'
append_number_text_emit:
    mov r8, r12
    sub r8, rsi
    mov rcx, rbx
    mov rdx, rsi
    call append_buffer
    add rsp, 104
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret

.globl trimmed_copy
trimmed_copy:
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    test rbx, rbx
    jne trimmed_copy_start_ok
    lea rbx, [rip + aben_rt_empty_text]
trimmed_copy_start_ok:
    mov rsi, rbx
trimmed_copy_skip_leading:
    mov al, BYTE PTR [rsi]
    test al, al
    je trimmed_copy_find_end
    cmp al, 9
    je trimmed_copy_leading_ws
    cmp al, 10
    je trimmed_copy_leading_ws
    cmp al, 11
    je trimmed_copy_leading_ws
    cmp al, 12
    je trimmed_copy_leading_ws
    cmp al, 13
    je trimmed_copy_leading_ws
    cmp al, 32
    je trimmed_copy_leading_ws
    jmp trimmed_copy_find_end
trimmed_copy_leading_ws:
    inc rsi
    jmp trimmed_copy_skip_leading
trimmed_copy_find_end:
    mov rcx, rsi
    call strlen
    lea rdi, [rsi + rax]
trimmed_copy_trim_trailing:
    cmp rdi, rsi
    je trimmed_copy_emit
    mov al, BYTE PTR [rdi - 1]
    cmp al, 9
    je trimmed_copy_trailing_ws
    cmp al, 10
    je trimmed_copy_trailing_ws
    cmp al, 11
    je trimmed_copy_trailing_ws
    cmp al, 12
    je trimmed_copy_trailing_ws
    cmp al, 13
    je trimmed_copy_trailing_ws
    cmp al, 32
    je trimmed_copy_trailing_ws
    jmp trimmed_copy_emit
trimmed_copy_trailing_ws:
    dec rdi
    jmp trimmed_copy_trim_trailing
trimmed_copy_emit:
    mov rcx, rsi
    mov rdx, rdi
    sub rdx, rsi
    call copy_range
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret

.globl text_before_copy
text_before_copy:
    push rbx
    push rsi
    sub rsp, 40
    mov rbx, rcx
    mov rsi, rdx
    test rbx, rbx
    jne text_before_copy_text_ok
    lea rbx, [rip + aben_rt_empty_text]
text_before_copy_text_ok:
    test rsi, rsi
    jne text_before_copy_piece_ok
    lea rsi, [rip + aben_rt_empty_text]
text_before_copy_piece_ok:
    mov al, BYTE PTR [rsi]
    test al, al
    jne text_before_copy_search
    mov rcx, rbx
    call duplicate_cstring
    jmp text_before_copy_done
text_before_copy_search:
    mov rcx, rbx
    mov rdx, rsi
    call strstr
    test rax, rax
    jne text_before_copy_found
    mov rcx, rbx
    call duplicate_cstring
    jmp text_before_copy_done
text_before_copy_found:
    mov rcx, rbx
    mov rdx, rax
    sub rdx, rbx
    call copy_range
text_before_copy_done:
    add rsp, 40
    pop rsi
    pop rbx
    ret

.globl text_after_copy
text_after_copy:
    push rbx
    push rsi
    sub rsp, 40
    mov rbx, rcx
    mov rsi, rdx
    test rbx, rbx
    jne text_after_copy_text_ok
    lea rbx, [rip + aben_rt_empty_text]
text_after_copy_text_ok:
    test rsi, rsi
    jne text_after_copy_piece_ok
    lea rsi, [rip + aben_rt_empty_text]
text_after_copy_piece_ok:
    mov al, BYTE PTR [rsi]
    test al, al
    jne text_after_copy_search
    mov rcx, rbx
    call duplicate_cstring
    jmp text_after_copy_done
text_after_copy_search:
    mov rcx, rbx
    mov rdx, rsi
    call strstr
    test rax, rax
    jne text_after_copy_found
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp text_after_copy_done
text_after_copy_found:
    mov rbx, rax
    mov rcx, rsi
    call strlen
    lea rcx, [rbx + rax]
    call duplicate_cstring
text_after_copy_done:
    add rsp, 40
    pop rsi
    pop rbx
    ret

.globl bytes_to_hex_string
bytes_to_hex_string:
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 40
    mov rbx, rcx
    mov rsi, rdx
    test rbx, rbx
    jne bytes_to_hex_string_bytes_ok
    test rsi, rsi
    je bytes_to_hex_string_bytes_ok
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp bytes_to_hex_string_done
bytes_to_hex_string_bytes_ok:
    lea rcx, [rsi * 2 + 1]
    call malloc
    test rax, rax
    jne bytes_to_hex_string_fill
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp bytes_to_hex_string_done
bytes_to_hex_string_fill:
    mov rdi, rax
    lea r12, [rip + aben_rt_hex_digits]
    xor r8, r8
bytes_to_hex_string_loop:
    cmp r8, rsi
    jae bytes_to_hex_string_finish
    mov al, BYTE PTR [rbx + r8]
    mov dl, al
    shr al, 4
    and edx, 15
    movzx ecx, al
    mov cl, BYTE PTR [r12 + rcx]
    mov BYTE PTR [rdi + r8 * 2], cl
    mov dl, BYTE PTR [r12 + rdx]
    mov BYTE PTR [rdi + r8 * 2 + 1], dl
    inc r8
    jmp bytes_to_hex_string_loop
bytes_to_hex_string_finish:
    mov BYTE PTR [rdi + rsi * 2], 0
    mov rax, rdi
bytes_to_hex_string_done:
    add rsp, 40
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret

.globl text_case_copy
text_case_copy:
    push rbx
    push rsi
    sub rsp, 40
    mov bl, dl
    mov rcx, rcx
    call duplicate_cstring
    test rax, rax
    jne text_case_copy_iter
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp text_case_copy_done
text_case_copy_iter:
    mov rsi, rax
text_case_copy_loop:
    mov cl, BYTE PTR [rsi]
    test cl, cl
    je text_case_copy_done
    test bl, bl
    je text_case_copy_lower
    cmp cl, 'a'
    jb text_case_copy_next
    cmp cl, 'z'
    ja text_case_copy_next
    sub BYTE PTR [rsi], 32
    jmp text_case_copy_next
text_case_copy_lower:
    cmp cl, 'A'
    jb text_case_copy_next
    cmp cl, 'Z'
    ja text_case_copy_next
    add BYTE PTR [rsi], 32
text_case_copy_next:
    inc rsi
    jmp text_case_copy_loop
text_case_copy_done:
    add rsp, 40
    pop rsi
    pop rbx
    ret

aben_text_equal_ignore_case_n:
    cmp rdx, r9
    jne aben_text_equal_ignore_case_n_false
    xor r10, r10
aben_text_equal_ignore_case_n_loop:
    cmp r10, rdx
    jae aben_text_equal_ignore_case_n_true
    mov al, BYTE PTR [rcx + r10]
    mov r11b, BYTE PTR [r8 + r10]
    cmp al, 'A'
    jb aben_text_equal_ignore_case_n_left_done
    cmp al, 'Z'
    ja aben_text_equal_ignore_case_n_left_done
    add al, 32
aben_text_equal_ignore_case_n_left_done:
    cmp r11b, 'A'
    jb aben_text_equal_ignore_case_n_right_done
    cmp r11b, 'Z'
    ja aben_text_equal_ignore_case_n_right_done
    add r11b, 32
aben_text_equal_ignore_case_n_right_done:
    cmp al, r11b
    jne aben_text_equal_ignore_case_n_false
    inc r10
    jmp aben_text_equal_ignore_case_n_loop
aben_text_equal_ignore_case_n_true:
    mov eax, 1
    ret
aben_text_equal_ignore_case_n_false:
    xor eax, eax
    ret

.globl header_lookup_copy
header_lookup_copy:
    push rbx
    push rsi
    push rdi
    push r12
    push r13
    sub rsp, 32
    mov rbx, rcx
    mov rsi, rdx
    test rbx, rbx
    je header_lookup_copy_empty
    test rsi, rsi
    je header_lookup_copy_empty
    mov al, BYTE PTR [rsi]
    test al, al
    je header_lookup_copy_empty
    mov rcx, rsi
    call strlen
    mov r13, rax
    mov r12, rbx
header_lookup_copy_line_loop:
    mov al, BYTE PTR [r12]
    test al, al
    je header_lookup_copy_empty
    mov rcx, r12
    lea rdx, [rip + aben_rt_crlf]
    call strstr
    test rax, rax
    jne header_lookup_copy_have_line_end
    mov rcx, r12
    call strlen
    lea rdi, [r12 + rax]
    jmp header_lookup_copy_find_colon
header_lookup_copy_have_line_end:
    mov rdi, rax
header_lookup_copy_find_colon:
    mov rcx, r12
    mov edx, 58
    mov r8, rdi
    sub r8, r12
    call memchr
    test rax, rax
    je header_lookup_copy_next_line
    mov rbx, rax
    mov rcx, r12
    mov rdx, rbx
    sub rdx, r12
    mov r8, rsi
    mov r9, r13
    call aben_text_equal_ignore_case_n
    test eax, eax
    je header_lookup_copy_next_line
    lea rbx, [rbx + 1]
header_lookup_copy_trim_left:
    cmp rbx, rdi
    jae header_lookup_copy_value_done
    mov al, BYTE PTR [rbx]
    cmp al, ' '
    je header_lookup_copy_trim_left_advance
    cmp al, 9
    je header_lookup_copy_trim_left_advance
    jmp header_lookup_copy_trim_right
header_lookup_copy_trim_left_advance:
    inc rbx
    jmp header_lookup_copy_trim_left
header_lookup_copy_trim_right:
    cmp rdi, rbx
    je header_lookup_copy_value_done
    mov al, BYTE PTR [rdi - 1]
    cmp al, ' '
    je header_lookup_copy_trim_right_reduce
    cmp al, 9
    je header_lookup_copy_trim_right_reduce
    jmp header_lookup_copy_value_done
header_lookup_copy_trim_right_reduce:
    dec rdi
    jmp header_lookup_copy_trim_right
header_lookup_copy_value_done:
    mov rcx, rbx
    mov rdx, rdi
    sub rdx, rbx
    call copy_range
    jmp header_lookup_copy_done
header_lookup_copy_next_line:
    mov al, BYTE PTR [rdi]
    test al, al
    je header_lookup_copy_empty
    lea r12, [rdi + 2]
    jmp header_lookup_copy_line_loop
header_lookup_copy_empty:
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
header_lookup_copy_done:
    add rsp, 32
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret

.globl text_replace_copy
text_replace_copy:
    push rbx
    push rsi
    push rdi
    push r12
    push r13
    push r14
    sub rsp, 40
    mov rbx, rcx
    mov rsi, rdx
    mov rdi, r8
    test rbx, rbx
    jne text_replace_copy_text_ok
    lea rbx, [rip + aben_rt_empty_text]
text_replace_copy_text_ok:
    test rsi, rsi
    jne text_replace_copy_from_ok
    lea rsi, [rip + aben_rt_empty_text]
text_replace_copy_from_ok:
    test rdi, rdi
    jne text_replace_copy_to_ok
    lea rdi, [rip + aben_rt_empty_text]
text_replace_copy_to_ok:
    mov al, BYTE PTR [rsi]
    test al, al
    jne text_replace_copy_init
    mov rcx, rbx
    call duplicate_cstring
    jmp text_replace_copy_done
text_replace_copy_init:
    lea r14, [rsp]
    xor eax, eax
    mov QWORD PTR [r14], rax
    mov QWORD PTR [r14 + 8], rax
    mov QWORD PTR [r14 + 16], rax
    mov rcx, rsi
    call strlen
    mov r12, rax
    mov rcx, rdi
    call strlen
    mov r13, rax
    mov rbx, rbx
text_replace_copy_loop:
    mov rcx, rbx
    mov rdx, rsi
    call strstr
    test rax, rax
    jne text_replace_copy_found
    mov rcx, rbx
    call strlen
    mov rcx, r14
    mov rdx, rbx
    mov r8, rax
    call append_buffer
    test eax, eax
    jne text_replace_copy_finish
    jmp text_replace_copy_fail
text_replace_copy_found:
    mov r9, rax
    mov rcx, r14
    mov rdx, rbx
    mov r8, r9
    sub r8, rbx
    call append_buffer
    test eax, eax
    je text_replace_copy_fail
    mov rcx, r14
    mov rdx, rdi
    mov r8, r13
    call append_buffer
    test eax, eax
    je text_replace_copy_fail
    lea rbx, [r9 + r12]
    jmp text_replace_copy_loop
text_replace_copy_finish:
    mov rax, QWORD PTR [r14]
    test rax, rax
    jne text_replace_copy_done
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp text_replace_copy_done
text_replace_copy_fail:
    mov rcx, QWORD PTR [r14]
    test rcx, rcx
    je text_replace_copy_fail_empty
    call free
text_replace_copy_fail_empty:
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
text_replace_copy_done:
    add rsp, 40
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret

.globl url_encode_copy
url_encode_copy:
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 56
    mov rbx, rcx
    test rbx, rbx
    jne url_encode_copy_text_ok
    lea rbx, [rip + aben_rt_empty_text]
url_encode_copy_text_ok:
    lea r12, [rsp]
    xor eax, eax
    mov QWORD PTR [r12], rax
    mov QWORD PTR [r12 + 8], rax
    mov QWORD PTR [r12 + 16], rax
    mov rsi, rbx
url_encode_copy_loop:
    mov al, BYTE PTR [rsi]
    test al, al
    je url_encode_copy_finish
    cmp al, 'A'
    jb url_encode_copy_check_lower
    cmp al, 'Z'
    jbe url_encode_copy_append_raw
url_encode_copy_check_lower:
    cmp al, 'a'
    jb url_encode_copy_check_digit
    cmp al, 'z'
    jbe url_encode_copy_append_raw
url_encode_copy_check_digit:
    cmp al, '0'
    jb url_encode_copy_check_symbol
    cmp al, '9'
    jbe url_encode_copy_append_raw
url_encode_copy_check_symbol:
    cmp al, '-'
    je url_encode_copy_append_raw
    cmp al, '_'
    je url_encode_copy_append_raw
    cmp al, '.'
    je url_encode_copy_append_raw
    cmp al, '~'
    je url_encode_copy_append_raw
    jmp url_encode_copy_append_encoded
url_encode_copy_append_raw:
    mov rcx, r12
    mov rdx, rsi
    mov r8d, 1
    call append_buffer
    test eax, eax
    je url_encode_copy_fail
    inc rsi
    jmp url_encode_copy_loop
url_encode_copy_append_encoded:
    lea rdi, [rsp + 32]
    mov BYTE PTR [rdi], '%'
    movzx eax, BYTE PTR [rsi]
    mov edx, eax
    shr eax, 4
    and edx, 15
    lea r9, [rip + aben_rt_hex_digits]
    movzx ecx, al
    mov al, BYTE PTR [r9 + rcx]
    mov BYTE PTR [rdi + 1], al
    mov dl, BYTE PTR [r9 + rdx]
    mov BYTE PTR [rdi + 2], dl
    mov rcx, r12
    mov rdx, rdi
    mov r8d, 3
    call append_buffer
    test eax, eax
    je url_encode_copy_fail
    inc rsi
    jmp url_encode_copy_loop
url_encode_copy_finish:
    mov rax, QWORD PTR [r12]
    test rax, rax
    jne url_encode_copy_done
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp url_encode_copy_done
url_encode_copy_fail:
    mov rcx, QWORD PTR [r12]
    test rcx, rcx
    je url_encode_copy_fail_empty
    call free
url_encode_copy_fail_empty:
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
url_encode_copy_done:
    add rsp, 56
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret

.globl aben_memory_read_cstring
aben_memory_read_cstring:
    test rcx, rcx
    jne aben_memory_read_cstring_dup
    lea rcx, [rip + aben_rt_empty_text]
aben_memory_read_cstring_dup:
    sub rsp, 40
    call duplicate_cstring
    add rsp, 40
    ret

.globl aben_string_concat
aben_string_concat:
    push rdi
    push rsi
    push rbx
    sub rsp, 32
    mov rdi, rcx
    mov rsi, rdx
    test rdi, rdi
    jne aben_string_concat_left_ok
    lea rdi, [rip + aben_rt_empty_text]
aben_string_concat_left_ok:
    test rsi, rsi
    jne aben_string_concat_right_ok
    lea rsi, [rip + aben_rt_empty_text]
aben_string_concat_right_ok:
    mov rcx, rdi
    call strlen
    mov rbx, rax
    mov rcx, rsi
    call strlen
    lea rcx, [rbx + rax + 1]
    call malloc
    test rax, rax
    jne aben_string_concat_copy
    lea rcx, [rip + aben_rt_empty_text]
    call duplicate_cstring
    jmp aben_string_concat_done
aben_string_concat_copy:
    mov rdx, rdi
    mov r8, rbx
    mov rcx, rax
    mov r9, rax
    call memcpy
    mov rcx, r9
    add rcx, rbx
    mov rdx, rsi
    call strlen
    lea r8, [rax + 1]
    mov rcx, r9
    add rcx, rbx
    mov rdx, rsi
    call memcpy
    mov rax, r9
aben_string_concat_done:
    add rsp, 32
    pop rbx
    pop rsi
    pop rdi
    ret

.globl aben_show_number
aben_show_number:
    sub rsp, 40
    mov edx, 1
    call aben_console_show_number
    add rsp, 40
    ret

.globl aben_show_number_inline
aben_show_number_inline:
    sub rsp, 40
    xor edx, edx
    call aben_console_show_number
    add rsp, 40
    ret

.globl aben_show_string
aben_show_string:
    test rcx, rcx
    jne aben_show_string_call
    lea rcx, [rip + aben_rt_empty_text]
aben_show_string_call:
    sub rsp, 40
    mov edx, 1
    call aben_console_show_text
    add rsp, 40
    ret

.globl aben_show_string_inline
aben_show_string_inline:
    test rcx, rcx
    jne aben_show_string_inline_call
    lea rcx, [rip + aben_rt_empty_text]
aben_show_string_inline_call:
    sub rsp, 40
    xor edx, edx
    call aben_console_show_text
    add rsp, 40
    ret

.globl aben_show_bool
aben_show_bool:
    test rcx, rcx
    je aben_show_bool_false
    mov ecx, 1
    sub rsp, 40
    mov edx, 1
    call aben_console_show_bool
    add rsp, 40
    ret
aben_show_bool_false:
    xor ecx, ecx
    sub rsp, 40
    mov edx, 1
    call aben_console_show_bool
    add rsp, 40
    ret

.globl aben_show_bool_inline
aben_show_bool_inline:
    sub rsp, 40
    test rcx, rcx
    setne cl
    movzx ecx, cl
    xor edx, edx
    call aben_console_show_bool
    add rsp, 40
    ret

.globl aben_show_nothing
aben_show_nothing:
    sub rsp, 40
    mov ecx, 1
    call aben_console_show_nothing
    add rsp, 40
    ret

.globl aben_show_nothing_inline
aben_show_nothing_inline:
    sub rsp, 40
    xor ecx, ecx
    call aben_console_show_nothing
    add rsp, 40
    ret
