;
; Buffer Definitions:
;
;
; Resource Bindings:
;
; Name                                 Type  Format         Dim      ID      HLSL Bind  Count
; ------------------------------ ---------- ------- ----------- ------- -------------- ------
;
target datalayout = "e-m:e-p:32:32-i1:32-i8:8-i16:16-i32:32-i64:64-f16:16-f32:32-f64:64-n8:16:32:64"
target triple = "dxil-ms-dx"

%struct.probe = type { float, i32 }
%struct.BuiltInTriangleIntersectionAttributes = type { [2 x float] }

define void @ch(%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*) {
  %3 = call float @dx.op.rayTCurrent.f32(i32 154)  ; RayTCurrent()
  %4 = getelementptr inbounds %struct.probe, %struct.probe* %0, i32 0, i32 0
  store float %3, float* %4, align 4
  %5 = getelementptr inbounds %struct.probe, %struct.probe* %0, i32 0, i32 1
  store i32 1, i32* %5, align 4
  ret void
}

; Function Attrs: nounwind readonly
declare float @dx.op.rayTCurrent.f32(i32) #0

attributes #0 = { nounwind readonly }

!llvm.ident = !{!0}
!dx.version = !{!1}
!dx.valver = !{!2}
!dx.shaderModel = !{!3}
!dx.dxrPayloadAnnotations = !{!4}
!dx.entryPoints = !{!7, !9}

!0 = !{!"sgl"}
!1 = !{i32 1, i32 6}
!2 = !{i32 1, i32 9}
!3 = !{!"lib", i32 6, i32 6}
!4 = !{i32 0, %struct.probe undef, !5}
!5 = !{!6, !6}
!6 = !{i32 0, i32 13107}
!7 = !{null, !"", null, null, !8}
!8 = !{i32 0, i64 8388608}
!9 = !{void (%struct.probe*, %struct.BuiltInTriangleIntersectionAttributes*)* @ch, !"ch", null, null, !10}
!10 = !{i32 8, i32 10, i32 6, i32 8, i32 7, i32 8, i32 5, !11}
!11 = !{i32 0}
