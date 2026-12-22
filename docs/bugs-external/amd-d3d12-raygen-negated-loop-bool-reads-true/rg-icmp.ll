;
; Buffer Definitions:
;
; Resource bind info for checked_values
; {
;
;   [4 x i8] (type annotation not present)
;
; }
;
;
; Resource Bindings:
;
; Name                                 Type  Format         Dim      ID      HLSL Bind  Count
; ------------------------------ ---------- ------- ----------- ------- -------------- ------
; checked_world                     texture     i32         ras      T0             t0     1
; checked_values                        UAV  struct         r/w      U0             u1     1
;
target datalayout = "e-m:e-p:32:32-i1:32-i8:8-i16:16-i32:32-i64:64-f16:16-f32:32-f64:64-n8:16:32:64"
target triple = "dxil-ms-dx"

%dx.types.Handle = type { i8* }
%struct.probe = type { float, i32 }
%dx.types.ResourceProperties = type { i32, i32 }
%sgl.resource.0.0 = type { i32 }
%sgl.resource.1.0 = type { i32 }

@checked_world = external constant %dx.types.Handle, align 4
@checked_values = external constant %dx.types.Handle, align 4

define void @rg() {
  %1 = alloca %struct.probe, align 4
  %2 = load %dx.types.Handle, %dx.types.Handle* @checked_world, align 4
  %3 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %2)  ; CreateHandleForLib(Resource)
  %4 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %3, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  %5 = load %dx.types.Handle, %dx.types.Handle* @checked_values, align 4
  %6 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %5)  ; CreateHandleForLib(Resource)
  %7 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %6, %dx.types.ResourceProperties { i32 4108, i32 4 })  ; AnnotateHandle(res,props)  resource: RWStructuredBuffer<stride=4>
  %8 = call i32 @dx.op.dispatchRaysIndex.i32(i32 145, i8 0)  ; DispatchRaysIndex(col)
  %9 = sitofp i32 %8 to float
  br label %10

; <label>:10                                      ; preds = %29, %0
  %11 = phi i32 [ 0, %0 ], [ %41, %29 ]
  %12 = phi float [ %9, %0 ], [ %35, %29 ]
  %13 = phi float [ 5.000000e-01, %0 ], [ %36, %29 ]
  %14 = phi float [ -1.000000e+00, %0 ], [ %37, %29 ]
  %15 = phi float [ 0.000000e+00, %0 ], [ %38, %29 ]
  %16 = phi float [ 0.000000e+00, %0 ], [ %39, %29 ]
  %17 = phi float [ 1.000000e+00, %0 ], [ %40, %29 ]
  %18 = phi i1 [ true, %0 ], [ %30, %29 ]
  %19 = icmp sle i32 %11, 2
  br i1 %19, label %20, label %42

; <label>:20                                      ; preds = %10
  %21 = getelementptr inbounds %struct.probe, %struct.probe* %1, i32 0, i32 0
  %22 = getelementptr inbounds %struct.probe, %struct.probe* %1, i32 0, i32 1
  store float 0.000000e+00, float* %21, align 4
  store i32 0, i32* %22, align 4
  call void @dx.op.traceRay.struct.probe(i32 157, %dx.types.Handle %4, i32 0, i32 255, i32 0, i32 2, i32 0, float %12, float %13, float %14, float 0.000000e+00, float %15, float %16, float %17, float 1.000000e+04, %struct.probe* %1)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %23 = load float, float* %21, align 4
  %24 = load i32, i32* %22, align 4
  %25 = fcmp fast olt float %23, 0.000000e+00
  br i1 %25, label %26, label %29

; <label>:26                                      ; preds = %20
  %27 = icmp eq i1 %18, false
  %28 = select i1 %27, float 1.000000e+00, float 5.000000e-01
  br label %42

; <label>:29                                      ; preds = %20
  %30 = icmp ne i32 %24, 0
  %31 = fsub fast float %23, 0x3F847AE140000000
  %32 = fmul fast float %15, %31
  %33 = fmul fast float %16, %31
  %34 = fmul fast float %17, %31
  %35 = fadd fast float %12, %32
  %36 = fadd fast float %13, %33
  %37 = fadd fast float %14, %34
  %38 = fsub fast float -0.000000e+00, %15
  %39 = fsub fast float -0.000000e+00, %16
  %40 = fsub fast float -0.000000e+00, %17
  %41 = add nsw i32 %11, 1
  br label %10

; <label>:42                                      ; preds = %26, %10
  %43 = phi float [ 0.000000e+00, %10 ], [ %28, %26 ]
  %44 = call i32 @dx.op.dispatchRaysIndex.i32(i32 145, i8 0)  ; DispatchRaysIndex(col)
  %45 = fmul fast float %43, 1.000000e+02
  %46 = fptosi float %45 to i32
  call void @dx.op.rawBufferStore.i32(i32 140, %dx.types.Handle %7, i32 %44, i32 0, i32 %46, i32 undef, i32 undef, i32 undef, i8 1, i32 4)  ; RawBufferStore(uav,index,elementOffset,value0,value1,value2,value3,mask,alignment)
  ret void
}

; Function Attrs: nounwind readonly
declare %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32, %dx.types.Handle) #0

; Function Attrs: nounwind readnone
declare %dx.types.Handle @dx.op.annotateHandle(i32, %dx.types.Handle, %dx.types.ResourceProperties) #1

; Function Attrs: nounwind readnone
declare i32 @dx.op.dispatchRaysIndex.i32(i32, i8) #1

; Function Attrs: nounwind
declare void @dx.op.traceRay.struct.probe(i32, %dx.types.Handle, i32, i32, i32, i32, i32, float, float, float, float, float, float, float, float, %struct.probe*) #2

; Function Attrs: nounwind
declare void @dx.op.rawBufferStore.i32(i32, %dx.types.Handle, i32, i32, i32, i32, i32, i32, i8, i32) #2

attributes #0 = { nounwind readonly }
attributes #1 = { nounwind readnone }
attributes #2 = { nounwind }

!llvm.ident = !{!0}
!dx.version = !{!1}
!dx.valver = !{!2}
!dx.shaderModel = !{!3}
!dx.resources = !{!4}
!dx.dxrPayloadAnnotations = !{!11}
!dx.entryPoints = !{!14, !16}

!0 = !{!"sgl"}
!1 = !{i32 1, i32 6}
!2 = !{i32 1, i32 9}
!3 = !{!"lib", i32 6, i32 6}
!4 = !{!5, !8, null, null}
!5 = !{!6}
!6 = !{i32 0, %sgl.resource.0.0* bitcast (%dx.types.Handle* @checked_world to %sgl.resource.0.0*), !"checked_world", i32 0, i32 0, i32 1, i32 16, i32 0, !7}
!7 = !{i32 0, i32 4}
!8 = !{!9}
!9 = !{i32 0, %sgl.resource.1.0* bitcast (%dx.types.Handle* @checked_values to %sgl.resource.1.0*), !"checked_values", i32 0, i32 1, i32 1, i32 12, i1 false, i1 false, i1 false, !10}
!10 = !{i32 1, i32 4}
!11 = !{i32 0, %struct.probe undef, !12}
!12 = !{!13, !13}
!13 = !{i32 0, i32 13107}
!14 = !{null, !"", null, !4, !15}
!15 = !{i32 0, i64 8388624}
!16 = !{void ()* @rg, !"rg", null, null, !17}
!17 = !{i32 8, i32 7, i32 5, !18}
!18 = !{i32 0}
