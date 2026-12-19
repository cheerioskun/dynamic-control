; Standalone IR test for the out-of-tree ShuntPlugin.
; Default threshold is 10 IR instructions: @tiny (2 insts) is skipped,
; @work (10 insts) is prepared.

target datalayout = "e-m:e-p:64:64-i64:64-n8:16:32:64-S128"

; CHECK: @__shunt_functions = internal constant [2 x { ptr, ptr, ptr, ptr, ptr, ptr, i64 }]
; CHECK-SAME: ptr @work, ptr @work.shunt_body, ptr @work.shunt_guard, ptr @work.shunt_enabled, ptr @work.shunt_hooks, i64 0
; CHECK-SAME: ptr @may_throw, ptr @may_throw.shunt_body, ptr @may_throw.shunt_guard, ptr @may_throw.shunt_enabled, ptr @may_throw.shunt_hooks, i64 1
; CHECK: @work.shunt_enabled = internal global i8 0{{(, section "\.bss\.shunt_enabled")?}}, align 1
; CHECK: @work.shunt_hooks = internal global ptr null, align 8
; CHECK: @may_throw.shunt_enabled = internal global i8 0{{(, section "\.bss\.shunt_enabled")?}}, align 1
; CHECK: @may_throw.shunt_hooks = internal global ptr null, align 8
; CHECK: @__shunt_module = internal global { ptr, i64, ptr } { ptr @__shunt_functions, i64 2, ptr null }
; CHECK: @llvm.global_ctors = appending global

declare i64 @ext_may_throw(i64)

define i64 @tiny(i64 %x) nounwind {
; CHECK-LABEL: define i64 @tiny(
; CHECK-NEXT: %result = add i64 %x, 2
; CHECK-NEXT: ret i64 %result
  %result = add i64 %x, 2
  ret i64 %result
}

define i64 @byval_skip(ptr byval([16 x i64]) %s) nounwind {
; CHECK-LABEL: define i64 @byval_skip(
; CHECK-NOT: byval_skip.shunt_enabled
; CHECK: ret i64
  %v0 = load i64, ptr %s
  %v1 = add i64 %v0, 1
  %v2 = add i64 %v1, 2
  %v3 = add i64 %v2, 3
  %v4 = add i64 %v3, 4
  %v5 = add i64 %v4, 5
  %v6 = add i64 %v5, 6
  %v7 = add i64 %v6, 7
  %v8 = add i64 %v7, 8
  %v9 = add i64 %v8, 9
  ret i64 %v9
}

@cg_table = internal constant [2 x ptr] [ptr blockaddress(@computed_goto, %l0), ptr blockaddress(@computed_goto, %l1)]

define i64 @computed_goto(i64 %idx, i64 %x) nounwind {
; CHECK-LABEL: define i64 @computed_goto(
; CHECK-NOT: computed_goto.shunt_enabled
; CHECK: indirectbr
  %p = getelementptr inbounds [2 x ptr], ptr @cg_table, i64 0, i64 %idx
  %addr = load ptr, ptr %p
  indirectbr ptr %addr, [label %l0, label %l1]
l0:
  %a1 = add i64 %x, 1
  %a2 = add i64 %a1, 2
  %a3 = add i64 %a2, 3
  %a4 = add i64 %a3, 4
  %a5 = add i64 %a4, 5
  %a6 = add i64 %a5, 6
  %a7 = add i64 %a6, 7
  ret i64 %a7
l1:
  %b1 = mul i64 %x, 3
  ret i64 %b1
}

define i64 @work(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e,
                 i64 %f, i64 %g, i64 %h, i64 %i, i64 %j) nounwind uwtable "frame-pointer"="all" {
; CHECK-LABEL: define i64 @work(
; CHECK-SAME: #[[WATTR:[0-9]+]]
; CHECK: %enabled = load atomic i8, ptr @work.shunt_enabled monotonic, align 1
; CHECK-NEXT: %is_enabled = icmp ne i8 %enabled, 0
; CHECK-NEXT: br i1 %is_enabled, label %guarded, label %fast
; CHECK: fast:
; CHECK-NEXT: [[FAST:%.*]] = musttail call i64 @work.shunt_body(
; CHECK-NEXT: ret i64 [[FAST]]
; CHECK: guarded:
; CHECK-NEXT: [[GUARD:%.*]] = musttail call i64 @work.shunt_guard(
; CHECK-NEXT: ret i64 [[GUARD]]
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

; CHECK-LABEL: define internal i64 @work.shunt_body(
; CHECK: ret i64

define i32 @main() nounwind {
; CHECK-LABEL: define i32 @main()
; CHECK-NOT: main.shunt_enabled
; CHECK: call void @__shunt_bootstrap()
; CHECK-NOT: __shunt_bootstrap
; CHECK: ret i32 0
  ret i32 0
}

define i64 @may_throw(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e,
                      i64 %f, i64 %g, i64 %h, i64 %i) uwtable {
; CHECK-LABEL: define i64 @may_throw(
; CHECK-NOT: personality
; CHECK: %enabled = load atomic i8, ptr @may_throw.shunt_enabled monotonic, align 1
; CHECK-NEXT: %is_enabled = icmp ne i8 %enabled, 0
; CHECK-NEXT: br i1 %is_enabled, label %guarded, label %fast
; CHECK: fast:
; CHECK-NEXT: [[MT_FAST:%.*]] = musttail call i64 @may_throw.shunt_body(
; CHECK-NEXT: ret i64 [[MT_FAST]]
; CHECK: guarded:
; CHECK-NEXT: [[MT_GUARD:%.*]] = musttail call i64 @may_throw.shunt_guard(
; CHECK-NEXT: ret i64 [[MT_GUARD]]
  %v0 = call i64 @ext_may_throw(i64 %a)
  %v1 = add i64 %v0, %b
  %v2 = add i64 %v1, %c
  %v3 = add i64 %v2, %d
  %v4 = add i64 %v3, %e
  %v5 = add i64 %v4, %f
  %v6 = add i64 %v5, %g
  %v7 = add i64 %v6, %h
  %v8 = add i64 %v7, %i
  ret i64 %v8
}

; CHECK-LABEL: define internal i64 @may_throw.shunt_body(
; CHECK: ret i64
; CHECK-LABEL: define internal i64 @work.shunt_guard(
; CHECK-SAME: #[[WATTR]]
; CHECK: %token_slot = alloca i64, align 8
; CHECK-NEXT: %hooks = call ptr @__shunt_fn_enter(ptr @work.shunt_hooks, ptr %token_slot)
; CHECK-NEXT: [[BODY:%.*]] = call i64 @work.shunt_body(
; CHECK-NEXT: %token = load i64, ptr %token_slot, align 8
; CHECK-NEXT: call void @__shunt_fn_leave(ptr %hooks, i64 %token)
; CHECK-NEXT: ret i64 [[BODY]]
; CHECK-LABEL: define internal i64 @may_throw.shunt_guard(
; CHECK-SAME: personality ptr @__gxx_personality_v0
; CHECK: %token_slot = alloca i64, align 8
; CHECK-NEXT: %hooks = call ptr @__shunt_fn_enter(ptr @may_throw.shunt_hooks, ptr %token_slot)
; CHECK-NEXT: [[MT_BODY:%.*]] = invoke i64 @may_throw.shunt_body(
; CHECK-NEXT: to label %normal unwind label %lpad
; CHECK: normal:
; CHECK-NEXT: %token = load i64, ptr %token_slot, align 8
; CHECK-NEXT: call void @__shunt_fn_leave(ptr %hooks, i64 %token)
; CHECK-NEXT: ret i64 [[MT_BODY]]
; CHECK: lpad:
; CHECK-NEXT: [[LP:%.*]] = landingpad { ptr, i32 }
; CHECK-NEXT: cleanup
; CHECK-NEXT: [[LP_TOK:%.*]] = load i64, ptr %token_slot, align 8
; CHECK-NEXT: call void @__shunt_fn_leave(ptr %hooks, i64 [[LP_TOK]])
; CHECK-NEXT: resume { ptr, i32 } [[LP]]
; CHECK-LABEL: define internal void @__shunt_init(
; CHECK: call void @__shunt_register_module(ptr @__shunt_module)
; CHECK: attributes #[[WATTR]] = { {{.*}}uwtable{{.*}}"frame-pointer"="all"{{.*}} }

; OPT-LABEL: define i64 @tiny(
; OPT-NOT: tiny.shunt_enabled
; OPT-LABEL: define i64 @work(
; OPT: load atomic i8, ptr @work.shunt_enabled monotonic, align 1
; OPT: musttail call i64 @work.shunt_body(
; OPT: musttail call i64 @work.shunt_guard(
; OPT-LABEL: define internal i64 @work.shunt_body(
; OPT-LABEL: define i64 @may_throw(
; OPT: load atomic i8, ptr @may_throw.shunt_enabled monotonic, align 1
; OPT: musttail call i64 @may_throw.shunt_body(
; OPT: musttail call i64 @may_throw.shunt_guard(
; OPT-LABEL: define internal i64 @may_throw.shunt_body(
; OPT-LABEL: define internal i64 @work.shunt_guard(
; OPT: alloca i64, align 8
; OPT: call ptr @__shunt_fn_enter(ptr @work.shunt_hooks, ptr
; OPT: call i64 @work.shunt_body(
; OPT: call void @__shunt_fn_leave(ptr %hooks, i64 {{%.*}})
; OPT-LABEL: define internal i64 @may_throw.shunt_guard(
; OPT: alloca i64, align 8
; OPT: call ptr @__shunt_fn_enter(ptr @may_throw.shunt_hooks, ptr
; OPT: invoke i64 @may_throw.shunt_body(
; OPT: landingpad { ptr, i32 }
; OPT: call void @__shunt_fn_leave(ptr %hooks, i64 {{%.*}})
; OPT: resume { ptr, i32 }

; OFF-NOT: __shunt_
; OFF-NOT: .shunt_enabled
; OFF: define i64 @work(
