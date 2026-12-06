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

define void @ms(%struct.probe*) {
  %2 = getelementptr inbounds %struct.probe, %struct.probe* %0, i32 0, i32 0
  store float -1.000000e+00, float* %2, align 4
  ret void
}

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
!9 = !{void (%struct.probe*)* @ms, !"ms", null, null, !10}
!10 = !{i32 8, i32 11, i32 6, i32 8, i32 5, !11}
!11 = !{i32 0}
