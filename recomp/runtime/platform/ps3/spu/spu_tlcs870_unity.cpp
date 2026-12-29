// Single translation unit build for Cell SPU 0 (TLCS-870) so spu-g++ -O3
// inlines RM8/WM8/READ8/decode/ALU helpers across files with zero call overhead.
#include "spu_tlcs870.cpp"
#include "../../../iomcu/tlcs870.cpp"
#include "../../../iomcu/tlcs870_ops.cpp"
#include "../../../iomcu/tlcs870_ops_prefix.cpp"
