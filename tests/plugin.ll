; Standalone IR test for the out-of-tree DynamicControlPlugin.
; Exercised via:
;   opt -load-pass-plugin=<plugin> -passes=dynamic-control -verify-each -S tests/plugin.ll | FileCheck tests/plugin.ll
;   opt -load-pass-plugin=<plugin> -passes='dynamic-control,dynamic-control' -verify-each -S tests/plugin.ll | FileCheck tests/plugin.ll
;   opt -load-pass-plugin=<plugin> -passes='default<O2>' -verify-each -S tests/plugin.ll | FileCheck tests/plugin.ll --check-prefix=OPT
;   opt -passes='default<O2>' -S tests/plugin.ll | FileCheck tests/plugin.ll --check-prefix=OFF

target datalayout = "e-m:e-p:64:64-i64:64-n8:16:32:64-S128"

@annotation = private constant [3 x i8] c"dc\00"
@file = private constant [2 x i8] c"x\00"
@llvm.global.annotations = appending global [2 x {ptr, ptr, ptr, i32, ptr}] [
  {ptr, ptr, ptr, i32, ptr} {ptr @foo, ptr @annotation, ptr @file, i32 1, ptr null},
  {ptr, ptr, ptr, i32, ptr} {ptr @notify, ptr @annotation, ptr @file, i32 2, ptr null}
]

; CHECK: @__dc_functions = internal constant [2 x { ptr, ptr, ptr, ptr }]
; CHECK-SAME: ptr @foo.dc_body, ptr @foo.dc_guard, ptr @foo.dc_target
; CHECK-SAME: ptr @notify.dc_body, ptr @notify.dc_guard, ptr @notify.dc_target
; CHECK: @foo.dc_target = internal global ptr @foo.dc_body, align 8
; CHECK: @notify.dc_target = internal global ptr @notify.dc_body, align 8
; CHECK: @__dc_module = internal global { ptr, i64, ptr } { ptr @__dc_functions, i64 2, ptr null }
; CHECK: @llvm.global_ctors = appending global

define i64 @foo(i64 %x) nounwind {
; CHECK-LABEL: define i64 @foo(
; CHECK: %destination = load atomic ptr, ptr @foo.dc_target acquire, align 8
; CHECK-NEXT: [[RESULT:%.*]] = musttail call i64 %destination(i64 %x)
; CHECK-NEXT: ret i64 [[RESULT]]
  %result = add i64 %x, 1
  ret i64 %result
}

define void @notify(ptr %p) nounwind {
; CHECK-LABEL: define void @notify(
; CHECK: load atomic ptr, ptr @notify.dc_target acquire, align 8
; CHECK: musttail call void %destination(ptr %p)
; CHECK-NEXT: ret void
  store i8 1, ptr %p
  ret void
}

define i64 @untouched(i64 %x) nounwind {
; CHECK-LABEL: define i64 @untouched(
; CHECK-NEXT: %result = add i64 %x, 2
  %result = add i64 %x, 2
  ret i64 %result
}

; CHECK-LABEL: define internal i64 @foo.dc_body(
; CHECK: add i64 %x, 1
; CHECK-LABEL: define internal i64 @foo.dc_guard(
; CHECK: call void @dc_acquire(ptr @__dc_functions)
; CHECK-NEXT: [[BODY:%.*]] = call i64 @foo.dc_body(
; CHECK-NEXT: call void @dc_release(ptr @__dc_functions)
; CHECK-NEXT: ret i64 [[BODY]]
; CHECK-LABEL: define internal void @notify.dc_guard(
; CHECK: call void @dc_acquire(
; CHECK: call void @notify.dc_body(
; CHECK: call void @dc_release(
; CHECK: ret void
; CHECK-LABEL: define internal void @__dc_init(
; CHECK: call void @__dc_register_module(ptr @__dc_module)

; OPT-LABEL: define i64 @foo(
; OPT: load atomic ptr, ptr @foo.dc_target acquire, align 8
; OPT: musttail call i64
; OPT-LABEL: define void @notify(
; OPT: load atomic ptr, ptr @notify.dc_target acquire, align 8
; OPT: musttail call void
; OPT-LABEL: define internal i64 @foo.dc_guard(
; OPT: call void @dc_acquire(
; OPT: call i64 @foo.dc_body(
; OPT: call void @dc_release(

; OFF-NOT: __dc_
; OFF-NOT: .dc_target
; OFF: define i64 @foo(
; OFF: add i64 %x, 1
