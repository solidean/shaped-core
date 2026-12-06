; shader hash: fd2c5212bd69cf5ce31c3c313f1ca239
;
; Buffer Definitions:
;
; Resource bind info for values
; {
;
;   int $Element;                                     ; Offset:    0 Size:     4
;
; }
;
;
; Resource Bindings:
;
; Name                                 Type  Format         Dim      ID      HLSL Bind  Count
; ------------------------------ ---------- ------- ----------- ------- -------------- ------
; world                             texture     i32         ras      T0             t0     1
; values                                UAV  struct         r/w      U0             u1     1
;
target datalayout = "e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64"
target triple = "dxil-ms-dx"

%dx.types.Handle = type { i8* }
%struct.probe = type { float, i32 }
%struct.BuiltInTriangleIntersectionAttributes = type { <2 x float> }
%struct.shadow = type { i32 }
%dx.types.ResourceProperties = type { i32, i32 }
%struct.RaytracingAccelerationStructure = type { i32 }
%"class.RWStructuredBuffer<int>" = type { i32 }

@"\01?world@@3URaytracingAccelerationStructure@@A" = external constant %dx.types.Handle, align 4
@"\01?values@@3V?$RWStructuredBuffer@H@@A" = external constant %dx.types.Handle, align 4

; Function Attrs: nounwind
define void @"\01?ms@@YAXUprobe@@@Z"(%struct.probe* noalias nocapture %p) #0 {
  %1 = getelementptr inbounds %struct.probe, %struct.probe* %p, i32 0, i32 0
  store float -1.000000e+00, float* %1, align 4
  ret void
}

; Function Attrs: nounwind
define void @"\01?ch@@YAXUprobe@@UBuiltInTriangleIntersectionAttributes@@@Z"(%struct.probe* noalias nocapture %p, %struct.BuiltInTriangleIntersectionAttributes* nocapture readnone %attributes) #0 {
  %1 = load %dx.types.Handle, %dx.types.Handle* @"\01?world@@3URaytracingAccelerationStructure@@A", align 4
  %2 = alloca %struct.shadow, align 8
  %3 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %1)  ; CreateHandleForLib(Resource)
  %4 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %3, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  %5 = getelementptr inbounds %struct.shadow, %struct.shadow* %2, i32 0, i32 0
  store i32 0, i32* %5, align 8
  call void @dx.op.traceRay.struct.shadow(i32 157, %dx.types.Handle %4, i32 12, i32 255, i32 1, i32 2, i32 1, float 0.000000e+00, float 0.000000e+00, float -5.000000e+00, float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float -1.000000e+00, float 1.000000e+00, %struct.shadow* nonnull %2)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %6 = call float @dx.op.rayTCurrent.f32(i32 154)  ; RayTCurrent()
  %7 = getelementptr inbounds %struct.probe, %struct.probe* %p, i32 0, i32 0
  store float %6, float* %7, align 4
  %8 = getelementptr inbounds %struct.probe, %struct.probe* %p, i32 0, i32 1
  store i32 1, i32* %8, align 4
  ret void
}

; Function Attrs: nounwind
define void @"\01?rg@@YAXXZ"() #0 {
  %1 = load %dx.types.Handle, %dx.types.Handle* @"\01?world@@3URaytracingAccelerationStructure@@A", align 4
  %2 = load %dx.types.Handle, %dx.types.Handle* @"\01?values@@3V?$RWStructuredBuffer@H@@A", align 4
  %3 = alloca %struct.probe, align 8
  %4 = call i32 @dx.op.dispatchRaysIndex.i32(i32 145, i8 0)  ; DispatchRaysIndex(col)
  %5 = sitofp i32 %4 to float
  %6 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %1)  ; CreateHandleForLib(Resource)
  %7 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %6, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  %8 = getelementptr inbounds %struct.probe, %struct.probe* %3, i32 0, i32 0
  store float 0.000000e+00, float* %8, align 8
  %9 = getelementptr inbounds %struct.probe, %struct.probe* %3, i32 0, i32 1
  store i32 0, i32* %9, align 4
  call void @dx.op.traceRay.struct.probe(i32 157, %dx.types.Handle %7, i32 0, i32 255, i32 0, i32 2, i32 0, float %5, float 5.000000e-01, float -1.000000e+00, float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00, float 1.000000e+04, %struct.probe* nonnull %3)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %10 = load float, float* %8, align 8
  %11 = fcmp fast olt float %10, 0.000000e+00
  br i1 %11, label %21, label %12

; <label>:12                                      ; preds = %0
  %13 = load i32, i32* %9, align 4
  %14 = icmp ne i32 %13, 0
  %15 = zext i1 %14 to i32
  %16 = fadd fast float %10, 0xBFF028F5C0000000
  %17 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %1)  ; CreateHandleForLib(Resource)
  %18 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %17, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  store float 0.000000e+00, float* %8, align 8
  store i32 0, i32* %9, align 4
  call void @dx.op.traceRay.struct.probe(i32 157, %dx.types.Handle %18, i32 0, i32 255, i32 0, i32 2, i32 0, float %5, float 5.000000e-01, float %16, float 0.000000e+00, float -0.000000e+00, float -0.000000e+00, float -1.000000e+00, float 1.000000e+04, %struct.probe* nonnull %3)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %19 = load float, float* %8, align 8
  %20 = fcmp fast olt float %19, 0.000000e+00
  br i1 %20, label %21, label %29

; <label>:21                                      ; preds = %29, %12, %0
  %22 = phi i32 [ 1, %0 ], [ %15, %12 ], [ %32, %29 ]
  %23 = icmp ne i32 %22, 0
  %24 = select i1 %23, i32 50, i32 100
  br label %25

; <label>:25                                      ; preds = %29, %21
  %26 = phi i32 [ %24, %21 ], [ 0, %29 ]
  %27 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %2)  ; CreateHandleForLib(Resource)
  %28 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %27, %dx.types.ResourceProperties { i32 4108, i32 4 })  ; AnnotateHandle(res,props)  resource: RWStructuredBuffer<stride=4>
  call void @dx.op.rawBufferStore.i32(i32 140, %dx.types.Handle %28, i32 %4, i32 0, i32 %26, i32 undef, i32 undef, i32 undef, i8 1, i32 4)  ; RawBufferStore(uav,index,elementOffset,value0,value1,value2,value3,mask,alignment)
  ret void

; <label>:29                                      ; preds = %12
  %30 = load i32, i32* %9, align 4
  %31 = icmp ne i32 %30, 0
  %32 = zext i1 %31 to i32
  %33 = fadd fast float %10, -1.000000e+00
  %34 = fsub fast float %33, %19
  %35 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %1)  ; CreateHandleForLib(Resource)
  %36 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %35, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  store float 0.000000e+00, float* %8, align 8
  store i32 0, i32* %9, align 4
  call void @dx.op.traceRay.struct.probe(i32 157, %dx.types.Handle %36, i32 0, i32 255, i32 0, i32 2, i32 0, float %5, float 5.000000e-01, float %34, float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00, float 1.000000e+04, %struct.probe* nonnull %3)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %37 = load float, float* %8, align 8
  %38 = fcmp fast olt float %37, 0.000000e+00
  br i1 %38, label %21, label %25
}

; Function Attrs: nounwind readonly
declare float @dx.op.rayTCurrent.f32(i32) #1

; Function Attrs: nounwind readnone
declare i32 @dx.op.dispatchRaysIndex.i32(i32, i8) #2

; Function Attrs: nounwind
declare void @dx.op.rawBufferStore.i32(i32, %dx.types.Handle, i32, i32, i32, i32, i32, i32, i8, i32) #0

; Function Attrs: nounwind
declare void @dx.op.traceRay.struct.shadow(i32, %dx.types.Handle, i32, i32, i32, i32, i32, float, float, float, float, float, float, float, float, %struct.shadow*) #0

; Function Attrs: nounwind
declare void @dx.op.traceRay.struct.probe(i32, %dx.types.Handle, i32, i32, i32, i32, i32, float, float, float, float, float, float, float, float, %struct.probe*) #0

; Function Attrs: nounwind readnone
declare %dx.types.Handle @dx.op.annotateHandle(i32, %dx.types.Handle, %dx.types.ResourceProperties) #2

; Function Attrs: nounwind readonly
declare %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32, %dx.types.Handle) #1

attributes #0 = { nounwind }
attributes #1 = { nounwind readonly }
attributes #2 = { nounwind readnone }

!llvm.ident = !{!0}
!dx.version = !{!1}
!dx.valver = !{!2}
!dx.shaderModel = !{!3}
!dx.resources = !{!4}
!dx.typeAnnotations = !{!11}
!dx.entryPoints = !{!19, !21, !24, !26}

!0 = !{!"dxcoob 1.9.2609.5 (01b62ad47)"}
!1 = !{i32 1, i32 6}
!2 = !{i32 1, i32 9}
!3 = !{!"lib", i32 6, i32 6}
!4 = !{!5, !8, null, null}
!5 = !{!6}
!6 = !{i32 0, %struct.RaytracingAccelerationStructure* bitcast (%dx.types.Handle* @"\01?world@@3URaytracingAccelerationStructure@@A" to %struct.RaytracingAccelerationStructure*), !"world", i32 0, i32 0, i32 1, i32 16, i32 0, !7}
!7 = !{i32 0, i32 4}
!8 = !{!9}
!9 = !{i32 0, %"class.RWStructuredBuffer<int>"* bitcast (%dx.types.Handle* @"\01?values@@3V?$RWStructuredBuffer@H@@A" to %"class.RWStructuredBuffer<int>"*), !"values", i32 0, i32 1, i32 1, i32 12, i1 false, i1 false, i1 false, !10}
!10 = !{i32 1, i32 4}
!11 = !{i32 1, void (%struct.probe*)* @"\01?ms@@YAXUprobe@@@Z", !12, void (%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*)* @"\01?ch@@YAXUprobe@@UBuiltInTriangleIntersectionAttributes@@@Z", !16, void ()* @"\01?rg@@YAXXZ", !18}
!12 = !{!13, !15}
!13 = !{i32 1, !14, !14}
!14 = !{}
!15 = !{i32 2, !14, !14}
!16 = !{!13, !15, !17}
!17 = !{i32 0, !14, !14}
!18 = !{!13}
!19 = !{null, !"", null, !4, !20}
!20 = !{i32 0, i64 16}
!21 = !{void (%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*)* @"\01?ch@@YAXUprobe@@UBuiltInTriangleIntersectionAttributes@@@Z", !"\01?ch@@YAXUprobe@@UBuiltInTriangleIntersectionAttributes@@@Z", null, null, !22}
!22 = !{i32 8, i32 10, i32 6, i32 8, i32 7, i32 8, i32 5, !23}
!23 = !{i32 0}
!24 = !{void (%struct.probe*)* @"\01?ms@@YAXUprobe@@@Z", !"\01?ms@@YAXUprobe@@@Z", null, null, !25}
!25 = !{i32 8, i32 11, i32 6, i32 8, i32 5, !23}
!26 = !{void ()* @"\01?rg@@YAXXZ", !"\01?rg@@YAXXZ", null, null, !27}
!27 = !{i32 8, i32 7, i32 5, !23}
