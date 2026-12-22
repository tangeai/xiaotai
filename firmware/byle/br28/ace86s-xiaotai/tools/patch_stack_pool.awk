# BR28 reserves a virtual stack window before the regular heap. Both archive
# members must agree on its boundary. Physical pages still come from the SDK
# on demand, and the SDK's 32 stack allocation records are unchanged.
BEGIN {
    physical_format = "[BR28-PAGES] kind=%u addr=%p request_bytes=%u request_pages=%u free_pages=%u"
    physical_format_bytes = length(physical_format) + 2
}

mode == "stack" {
    if (/^%struct\.info = type \{ i8\*, i32 \}/) registry_info++
    if (/^@stack_mem = internal global %struct\._STACK_MEM zeroinitializer/) registry_global++
    if (/^%struct\._STACK_MEM = type/ && sub(/\[32 x i32\]/, "[64 x i32]"))
        bitmap++
    if (/i32 0, i32 2\), align 4/ && sub(/store i32 4325376,/, "store i32 4456448,"))
        end_address++
    if (/i32 0, i32 3\), align 4/ && sub(/store i32 131072,/, "store i32 262144,"))
        byte_count++
    if (/i32 0, i32 [56]\), align [24]/ && sub(/store i16 1024,/, "store i16 2048,"))
        bounds++
    if (sub(/phi i16 \[ 1024, %entry \]/, "phi i16 [ 2048, %entry ]"))
        loop_start++
    if (/@printf_buf.*%struct\._STACK_MEM\* @stack_mem/ && sub(/i32 128\)/, "i32 256)"))
        dumps++
}
mode == "heap" {
    if (!physical_format_added && /^define /) {
        printf "@xiaotai_physical_format = private unnamed_addr constant [%u x i8] c\"%s\\0A\\00\", align 1\n\n", physical_format_bytes, physical_format
        physical_format_added = 1
    }
    if (/^define .*@vmem_start\(/) in_heap_start = 1
    if (in_heap_start && sub(/add i32 %0, 131072,/, "add i32 %0, 262144,"))
        heap_start++
    if (/^define .*@vmalloc_\(i8\* %addr, i32 %size\)/) physical_kind = 1
    if (/^define .*@vmalloc_v2\(i8\* %addr, i32 %size\)/) physical_kind = 2
    if (physical_kind && /%cmp = icmp ult i32 %call, %div,/ &&
        match($0, /!dbg ![0-9]+/)) {
        physical_location = substr($0, RSTART, RLENGTH)
        physical_compare++
    }
    if (physical_kind == 1 && /^  br i1 %cmp, label %do.end6,/) physical_branch++
    if (physical_kind == 2 && /^  br i1 %cmp, label %if.then3,/) physical_branch++
    if ((physical_kind == 1 && /^do.end6:/) || (physical_kind == 2 && /^if.then3:/)) {
        print
        # The SDK already prints in this failure path while holding its page
        # lock. Reuse printf before the existing dump, using only saved values.
        printf "  %%xiaotai.physical_report = call i32 (i8*, ...) @printf(i8* getelementptr inbounds ([%u x i8], [%u x i8]* @xiaotai_physical_format, i32 0, i32 0), i32 %u, i8* %%addr, i32 %%size, i32 %%div, i32 %%call), %s\n", physical_format_bytes, physical_format_bytes, physical_kind, physical_location
        physical_report++
        next
    }
    if (/^}/) {
        in_heap_start = 0
        physical_kind = 0
        physical_location = ""
    }
}
{ print }
END {
    if ((mode == "heap" && (heap_start != 1 || physical_report != 2 ||
         physical_compare != 2 || physical_branch != 2)) ||
        (mode == "stack" && (registry_info != 1 || registry_global != 1 || bitmap != 1 || end_address != 1 ||
         byte_count != 1 || bounds != 2 || loop_start != 1 || dumps != 4))) {
        print "error: unexpected BR28 stack or virtual heap layout" > "/dev/stderr"
        exit 1
    }
    if (mode == "stack") {
        # Read the actual 32 registration entries under the same SDK page lock.
        # This is a read-only SDK integration probe; TiRTC archives are untouched.
        print "define i32 @xiaotai_stack_registry_mask() {"
        print "entry:"
        print "  call void (...) @local_irq_disable()"
        print "  br label %scan"
        print "scan:"
        print "  %i = phi i32 [ 0, %entry ], [ %next, %scan ]"
        print "  %mask = phi i32 [ 0, %entry ], [ %combined, %scan ]"
        print "  %slot = getelementptr inbounds %struct._STACK_MEM, %struct._STACK_MEM* @stack_mem, i32 0, i32 7, i32 %i, i32 0"
        print "  %ptr = load volatile i8*, i8** %slot, align 4"
        print "  %used = icmp ne i8* %ptr, null"
        print "  %bit = shl i32 1, %i"
        print "  %value = select i1 %used, i32 %bit, i32 0"
        print "  %combined = or i32 %mask, %value"
        print "  %next = add i32 %i, 1"
        print "  %again = icmp ult i32 %next, 32"
        print "  br i1 %again, label %scan, label %done"
        print "done:"
        print "  call void (...) @local_irq_enable()"
        print "  ret i32 %combined"
        print "}"
    }
}
