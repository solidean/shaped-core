---
created: 2026-12-03
refs:
  - file: libs/graphics/shaped-graphics/tests/differential/corpus/half_math.sgl:7
  - issue: bug-sg-diff-half-math-unrounded-on-nvidia-vulkan
closed: 2026-12-06
resolution: fixed
---

# Retire half_math.sgl's known nvidia vulkan lines: driver 621.47 rounds the half round trip

On an RTX 5080 with driver 621.47, half_math.sgl agrees with its reference and with the interpreter on vulkan, through DXC and through SGL's binary.
So both differential tests fail on its \`known nvidia vulkan bug-sg-diff-half-math-unrounded-on-nvidia-vulkan\` lines, as designed for a fixed driver.
Driver 610.88 still diverged; the issue was found on an RTX 4090.
To decide: retire the two lines and close bug-sg-diff-half-math-unrounded-on-nvidia-vulkan as fixed in 621.47, which makes machines on older drivers fail, or key known lines by driver version.
