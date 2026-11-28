; Standalone IR test for the out-of-tree DynamicControlPlugin.
; Default threshold is 10 IR instructions: @tiny (2 insts) is skipped,
; @work (10 insts) is prepared.

target datalayout = "e-m:e-p:64:64-i64:64-n8:16:32:64-S128"

; CHECK: @__dc_functions = internal constant [1 x { ptr, ptr, ptr, ptr, ptr, ptr }]
; CHECK-SAME: ptr @work, ptr @work.dc_body, ptr @work.dc_guard, ptr @work.dc_target, ptr @work.dc_hooks
; CHECK: @work.dc_target = internal global ptr @work.dc_body, align 8
; CHECK: @work.dc_hooks = internal global ptr null, align 8
; CHECK: @__dc_module = internal global { ptr, i64, ptr } { ptr @__dc_functions, i64 1, ptr null }
; CHECK: @llvm.global_ctors = appending global

define i64 @tiny(i64 %x) nounwind {
; CHECK-LABEL: define i64 @tiny(
; CHECK-NEXT: %result = add i64 %x, 2
; CHECK-NEXT: ret i64 %result
  %result = add i64 %x, 2
  ret i64 %result
}

define i64 @work(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e,
                 i64 %f, i64 %g, i64 %h, i64 %i, i64 %j) nounwind {
; CHECK-LABEL: define i64 @work(
; CHECK: %destination = load atomic ptr, ptr @work.dc_target acquire, align 8
; CHECK-NEXT: [[RESULT:%.*]] = musttail call i64 %destination(
; CHECK-NEXT: ret i64 [[RESULT]]
  %s1 = add i64 %a, %b
  %s2 = add i64 %s1, %c
  %s3 = add i64 %s2, %d
  %s4 = add i64 %s3, %e
  %s5 = add i64 %s4, %f
  %s6 = add i64 %s5, %g
  %s7 = add i64 %s6, %h
  %s8 = add i64 %s7, %i
  %s9 = add i64 %s8, %j
  ret i64 %s9
}

; CHECK-LABEL: define internal i64 @work.dc_body(
; CHECK: ret i64
; CHECK-LABEL: define internal i64 @work.dc_guard(
; CHECK: %hooks = call ptr @__dc_enter(ptr @__dc_functions)
; CHECK-NEXT: [[BODY:%.*]] = call i64 @work.dc_body(
; CHECK-NEXT: call void @__dc_exit(ptr %hooks)
; CHECK-NEXT: ret i64 [[BODY]]
; CHECK-LABEL: define internal void @__dc_init(
; CHECK: call void @__dc_register_module(ptr @__dc_module)

; OPT-LABEL: define i64 @tiny(
; OPT-NOT: tiny.dc_target
; OPT-LABEL: define i64 @work(
; OPT: load atomic ptr, ptr @work.dc_target acquire, align 8
; OPT: musttail call i64
; OPT-LABEL: define internal i64 @work.dc_guard(
; OPT: call ptr @__dc_enter(
; OPT: call i64 @work.dc_body(
; OPT: call void @__dc_exit(

; OFF-NOT: __dc_
; OFF-NOT: .dc_target
; OFF: define i64 @work(
