;
; Buffer Definitions:
;
;
; Resource Bindings:
;
; Name                                 Type  Format         Dim      ID      HLSL Bind  Count
; ------------------------------ ---------- ------- ----------- ------- -------------- ------
; checked_world                     texture     i32         ras      T0             t0     1
;
target datalayout = "e-m:e-p:32:32-i1:32-i8:8-i16:16-i32:32-i64:64-f16:16-f32:32-f64:64-n8:16:32:64"
target triple = "dxil-ms-dx"

%dx.types.Handle = type { i8* }
%struct.probe = type { float, i32 }
%struct.BuiltInTriangleIntersectionAttributes = type { [2 x float] }
%struct.shadow = type { i32 }
%dx.types.ResourceProperties = type { i32, i32 }
%sgl.resource.0.0 = type { i32 }

@checked_world = external constant %dx.types.Handle, align 4

define void @ch(%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*) {
  %3 = alloca %struct.shadow, align 4
  %4 = load %dx.types.Handle, %dx.types.Handle* @checked_world, align 4
  %5 = call %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32 160, %dx.types.Handle %4)  ; CreateHandleForLib(Resource)
  %6 = call %dx.types.Handle @dx.op.annotateHandle(i32 216, %dx.types.Handle %5, %dx.types.ResourceProperties { i32 16, i32 0 })  ; AnnotateHandle(res,props)  resource: RTAccelerationStructure
  %7 = call float @dx.op.rayTCurrent.f32(i32 154)  ; RayTCurrent()
  %8 = getelementptr inbounds %struct.shadow, %struct.shadow* %3, i32 0, i32 0
  store i32 0, i32* %8, align 4
  call void @dx.op.traceRay.struct.shadow(i32 157, %dx.types.Handle %6, i32 12, i32 255, i32 1, i32 2, i32 1, float 0.000000e+00, float 0.000000e+00, float -5.000000e+00, float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float -1.000000e+00, float 1.000000e+00, %struct.shadow* %3)  ; TraceRay(AccelerationStructure,RayFlags,InstanceInclusionMask,RayContributionToHitGroupIndex,MultiplierForGeometryContributionToShaderIndex,MissShaderIndex,Origin_X,Origin_Y,Origin_Z,TMin,Direction_X,Direction_Y,Direction_Z,TMax,payload)
  %9 = getelementptr inbounds %struct.probe, %struct.probe* %0, i32 0, i32 0
  store float %7, float* %9, align 4
  %10 = getelementptr inbounds %struct.probe, %struct.probe* %0, i32 0, i32 1
  store i32 1, i32* %10, align 4
  ret void
}

; Function Attrs: nounwind readonly
declare %dx.types.Handle @dx.op.createHandleForLib.dx.types.Handle(i32, %dx.types.Handle) #0

; Function Attrs: nounwind readnone
declare %dx.types.Handle @dx.op.annotateHandle(i32, %dx.types.Handle, %dx.types.ResourceProperties) #1

; Function Attrs: nounwind readonly
declare float @dx.op.rayTCurrent.f32(i32) #0

; Function Attrs: nounwind
declare void @dx.op.traceRay.struct.shadow(i32, %dx.types.Handle, i32, i32, i32, i32, i32, float, float, float, float, float, float, float, float, %struct.shadow*) #2

attributes #0 = { nounwind readonly }
attributes #1 = { nounwind readnone }
attributes #2 = { nounwind }

!llvm.ident = !{!0}
!dx.version = !{!1}
!dx.valver = !{!2}
!dx.shaderModel = !{!3}
!dx.resources = !{!4}
!dx.dxrPayloadAnnotations = !{!8}
!dx.entryPoints = !{!12, !14}

!0 = !{!"sgl"}
!1 = !{i32 1, i32 6}
!2 = !{i32 1, i32 9}
!3 = !{!"lib", i32 6, i32 6}
!4 = !{!5, null, null, null}
!5 = !{!6}
!6 = !{i32 0, %sgl.resource.0.0* bitcast (%dx.types.Handle* @checked_world to %sgl.resource.0.0*), !"checked_world", i32 0, i32 0, i32 1, i32 16, i32 0, !7}
!7 = !{i32 0, i32 4}
!8 = !{i32 0, %struct.probe undef, !9, %struct.shadow undef, !11}
!9 = !{!10, !10}
!10 = !{i32 0, i32 13107}
!11 = !{!10}
!12 = !{null, !"", null, !4, !13}
!13 = !{i32 0, i64 8388608}
!14 = !{void (%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*)* @ch, !"ch", null, null, !15}
!15 = !{i32 8, i32 10, i32 6, i32 8, i32 7, i32 8, i32 5, !16}
!16 = !{i32 0}
