#include "../check/check-test-support.hh"

#include <clean-core/math/bit.hh>
#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/interpret/scalar.hh>

// EVAL-153: a builtin IEEE 754 has no operation for is computed in f64 by SGL's soft maths and rounded once to its type,
// which F1 (LEGAL-58) folds and the interpreter runs alike. These are its hard cases, each against the value nearest
// the exact one, computed beside this file at 120 digits (Python's decimal): arguments nearest a multiple of pi / 2,
// reduced by parts below 2^19 and exactly above it, the series' switch points, the ends of each domain, overflow,
// underflow and the subnormals, and the halves whose exact value lies nearest a midpoint of two halves.

using namespace sgl_test;
using sgl::check::scalar;
using sgl::check::value_kind;

namespace
{
struct float_case
{
    cc::string_view name;
    u32 x = 0;
    u32 y = 0;
    u32 rounded = 0;
    bool is_near_midpoint = false;
};

struct half_case
{
    cc::string_view name;
    u32 x = 0;
    u32 rounded = 0;
};

/// name, x, y, the float nearest the exact value, and whether that value lies within 2^-20 of a last place of a midpoint
constexpr float_case k_float_cases[] = {
    {"sin", 0x47697a5fu, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x47697a5fu, 0x00000000u, 0x3883dd0bu, false},
    {"tan", 0x47697a5fu, 0x00000000u, 0xc6787fe0u, false},
    {"sin", 0x48247869u, 0x00000000u, 0xb87639c5u, false},
    {"cos", 0x48247869u, 0x00000000u, 0xbf800000u, false},
    {"tan", 0x48247869u, 0x00000000u, 0x387639c6u, false},
    {"sin", 0x48fb2092u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x48fb2092u, 0x00000000u, 0xb7bfbfbbu, false},
    {"tan", 0x48fb2092u, 0x00000000u, 0x472ae3dfu, false},
    {"sin", 0x48cd246fu, 0x00000000u, 0x340b5715u, false},
    {"cos", 0x48cd246fu, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x48cd246fu, 0x00000000u, 0x340b5715u, false},
    {"sin", 0x4882665eu, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x4882665eu, 0x00000000u, 0xb31386d1u, false},
    {"tan", 0x4882665eu, 0x00000000u, 0x4bde1da8u, false},
    {"sin", 0x6f79be45u, 0x00000000u, 0x3f800000u, false},
    {"sin", 0xef79be45u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x6f79be45u, 0x00000000u, 0xb0ddeea9u, false},
    {"cos", 0xef79be45u, 0x00000000u, 0xb0ddeea9u, false},
    {"tan", 0x6f79be45u, 0x00000000u, 0xce13a60eu, false},
    {"tan", 0xef79be45u, 0x00000000u, 0x4e13a60eu, false},
    {"sin", 0x50a3e87fu, 0x00000000u, 0x3f800000u, false},
    {"sin", 0xd0a3e87fu, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x50a3e87fu, 0x00000000u, 0xb10a4ed8u, false},
    {"cos", 0xd0a3e87fu, 0x00000000u, 0xb10a4ed8u, false},
    {"tan", 0x50a3e87fu, 0x00000000u, 0xcdeceba8u, false},
    {"tan", 0xd0a3e87fu, 0x00000000u, 0x4deceba8u, false},
    {"sin", 0x437ce5f1u, 0x00000000u, 0x3f800000u, false},
    {"sin", 0xc37ce5f1u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x437ce5f1u, 0x00000000u, 0xb18fd1deu, false},
    {"cos", 0xc37ce5f1u, 0x00000000u, 0xb18fd1deu, false},
    {"tan", 0x437ce5f1u, 0x00000000u, 0xcd63d737u, false},
    {"tan", 0xc37ce5f1u, 0x00000000u, 0x4d63d737u, false},
    {"sin", 0x6a1976f1u, 0x00000000u, 0x3f800000u, false},
    {"sin", 0xea1976f1u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x6a1976f1u, 0x00000000u, 0xb1de3bdfu, false},
    {"cos", 0xea1976f1u, 0x00000000u, 0xb1de3bdfu, false},
    {"tan", 0x6a1976f1u, 0x00000000u, 0xcd1372c2u, false},
    {"tan", 0xea1976f1u, 0x00000000u, 0x4d1372c2u, false},
    {"sin", 0x53b146a6u, 0x00000000u, 0xbf800000u, false},
    {"sin", 0xd3b146a6u, 0x00000000u, 0x3f800000u, false},
    {"cos", 0x53b146a6u, 0x00000000u, 0xb1eda4f2u, false},
    {"cos", 0xd3b146a6u, 0x00000000u, 0xb1eda4f2u, false},
    {"tan", 0x53b146a6u, 0x00000000u, 0x4d09e302u, false},
    {"tan", 0xd3b146a6u, 0x00000000u, 0xcd09e302u, false},
    {"sin", 0x3fc90fdau, 0x00000000u, 0x3f800000u, false},
    {"cos", 0x3fc90fdau, 0x00000000u, 0x33a22169u, false},
    {"tan", 0x3fc90fdau, 0x00000000u, 0x4b4a1bdau, false},
    {"sin", 0x3fc90fdbu, 0x00000000u, 0x3f800000u, false},
    {"cos", 0x3fc90fdbu, 0x00000000u, 0xb33bbd2eu, false},
    {"tan", 0x3fc90fdbu, 0x00000000u, 0xcbae8a4au, false},
    {"sin", 0x3fc90fdcu, 0x00000000u, 0x3f800000u, false},
    {"cos", 0x3fc90fdcu, 0x00000000u, 0xb42eef4cu, false},
    {"tan", 0x3fc90fdcu, 0x00000000u, 0xcabb50c8u, false},
    {"sin", 0x40490fdau, 0x00000000u, 0x34222169u, false},
    {"cos", 0x40490fdau, 0x00000000u, 0xbf800000u, false},
    {"tan", 0x40490fdau, 0x00000000u, 0xb4222169u, false},
    {"sin", 0x40490fdbu, 0x00000000u, 0xb3bbbd2eu, false},
    {"cos", 0x40490fdbu, 0x00000000u, 0xbf800000u, false},
    {"tan", 0x40490fdbu, 0x00000000u, 0x33bbbd2eu, false},
    {"sin", 0x40490fdcu, 0x00000000u, 0xb4aeef4cu, false},
    {"cos", 0x40490fdcu, 0x00000000u, 0xbf800000u, false},
    {"tan", 0x40490fdcu, 0x00000000u, 0x34aeef4cu, false},
    {"sin", 0x4096cbe3u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x4096cbe3u, 0x00000000u, 0xb4f9990fu, false},
    {"tan", 0x4096cbe3u, 0x00000000u, 0x4a03487eu, false},
    {"sin", 0x4096cbe4u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x4096cbe4u, 0x00000000u, 0x324cde2eu, false},
    {"tan", 0x4096cbe4u, 0x00000000u, 0xcc9ff26du, false},
    {"sin", 0x4096cbe5u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x4096cbe5u, 0x00000000u, 0x35033379u, false},
    {"tan", 0x4096cbe5u, 0x00000000u, 0xc9f9c10bu, false},
    {"sin", 0x40c90fdau, 0x00000000u, 0xb4a22169u, false},
    {"cos", 0x40c90fdau, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x40c90fdau, 0x00000000u, 0xb4a22169u, false},
    {"sin", 0x40c90fdbu, 0x00000000u, 0x343bbd2eu, false},
    {"cos", 0x40c90fdbu, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x40c90fdbu, 0x00000000u, 0x343bbd2eu, false},
    {"sin", 0x40c90fdcu, 0x00000000u, 0x352eef4cu, false},
    {"cos", 0x40c90fdcu, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x40c90fdcu, 0x00000000u, 0x352eef4cu, false},
    {"sin", 0x412feddeu, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x412feddeu, 0x00000000u, 0xb5a6ee9eu, false},
    {"tan", 0x412feddeu, 0x00000000u, 0x49444b9eu, false},
    {"sin", 0x412feddfu, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x412feddfu, 0x00000000u, 0xb49bba77u, false},
    {"tan", 0x412feddfu, 0x00000000u, 0x4a526aebu, false},
    {"sin", 0x412fede0u, 0x00000000u, 0xbf800000u, false},
    {"cos", 0x412fede0u, 0x00000000u, 0x353222c4u, false},
    {"tan", 0x412fede0u, 0x00000000u, 0xc9b7f315u, false},
    {"sin", 0x431d1462u, 0x00000000u, 0xb74eaa1au, false},
    {"cos", 0x431d1462u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x431d1462u, 0x00000000u, 0xb74eaa1au, false},
    {"sin", 0x431d1463u, 0x00000000u, 0x36455799u, false},
    {"cos", 0x431d1463u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x431d1463u, 0x00000000u, 0x36455799u, false},
    {"sin", 0x431d1464u, 0x00000000u, 0x3798aaf3u, false},
    {"cos", 0x431d1464u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x431d1464u, 0x00000000u, 0x3798aaf3u, false},
    {"sin", 0x44c4597bu, 0x00000000u, 0xb88254a0u, false},
    {"cos", 0x44c4597bu, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x44c4597bu, 0x00000000u, 0xb88254a0u, false},
    {"sin", 0x44c4597cu, 0x00000000u, 0x387b56bfu, false},
    {"cos", 0x44c4597cu, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x44c4597cu, 0x00000000u, 0x387b56bfu, false},
    {"sin", 0x44c4597du, 0x00000000u, 0x393ed5b0u, false},
    {"cos", 0x44c4597du, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x44c4597du, 0x00000000u, 0x393ed5b0u, false},
    {"sin", 0x48ffffffu, 0x00000000u, 0x3e0c03d2u, false},
    {"cos", 0x48ffffffu, 0x00000000u, 0x3f7d987bu, false},
    {"sin", 0x49000000u, 0x00000000u, 0x3e2ba40fu, false},
    {"cos", 0x49000000u, 0x00000000u, 0x3f7c60ccu, false},
    {"sin", 0x49000001u, 0x00000000u, 0x3e6a5bf4u, false},
    {"cos", 0x49000001u, 0x00000000u, 0x3f793488u, false},
    {"sin", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"cos", 0x0da24260u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"sin", 0x33d6bf95u, 0x00000000u, 0x33d6bf95u, false},
    {"cos", 0x33d6bf95u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x33d6bf95u, 0x00000000u, 0x33d6bf95u, false},
    {"sin", 0x3f000000u, 0x00000000u, 0x3ef57744u, false},
    {"cos", 0x3f000000u, 0x00000000u, 0x3f60a940u, false},
    {"tan", 0x3f000000u, 0x00000000u, 0x3f0bda7bu, false},
    {"sin", 0x3f490fdbu, 0x00000000u, 0x3f3504f3u, false},
    {"cos", 0x3f490fdbu, 0x00000000u, 0x3f3504f3u, false},
    {"tan", 0x3f490fdbu, 0x00000000u, 0x3f800000u, false},
    {"sin", 0x501502f9u, 0x00000000u, 0xbef99a64u, false},
    {"cos", 0x501502f9u, 0x00000000u, 0x3f5f84c5u, false},
    {"tan", 0x501502f9u, 0x00000000u, 0xbf0ef000u, false},
    {"sin", 0xd01502f9u, 0x00000000u, 0x3ef99a64u, false},
    {"cos", 0xd01502f9u, 0x00000000u, 0x3f5f84c5u, false},
    {"tan", 0xd01502f9u, 0x00000000u, 0x3f0ef000u, false},
    {"sin", 0x7f7fffffu, 0x00000000u, 0xbf0599b3u, false},
    {"cos", 0x7f7fffffu, 0x00000000u, 0x3f5a5f96u, false},
    {"tan", 0x7f7fffffu, 0x00000000u, 0xbf1c9ecau, false},
    {"sin", 0xff7fffffu, 0x00000000u, 0x3f0599b3u, false},
    {"cos", 0xff7fffffu, 0x00000000u, 0x3f5a5f96u, false},
    {"tan", 0xff7fffffu, 0x00000000u, 0x3f1c9ecau, false},
    {"sin", 0x00000001u, 0x00000000u, 0x00000001u, false},
    {"cos", 0x00000001u, 0x00000000u, 0x3f800000u, false},
    {"tan", 0x00000001u, 0x00000000u, 0x00000001u, false},
    {"exp", 0x42b17217u, 0x00000000u, 0x7f7fff84u, false},
    {"exp", 0x42b00000u, 0x00000000u, 0x7ef882b7u, false},
    {"exp", 0x42ae0000u, 0x00000000u, 0x7e36d809u, false},
    {"exp", 0xc2aeac4fu, 0x00000000u, 0x00800026u, false},
    {"exp", 0xc2aeac50u, 0x00000000u, 0x007fffe6u, false},
    {"exp", 0xc2c80000u, 0x00000000u, 0x0000001bu, false},
    {"exp", 0xc2ce0000u, 0x00000000u, 0x00000001u, false},
    {"exp", 0xc2cff1aau, 0x00000000u, 0x00000001u, false},
    {"exp", 0x33d6bf95u, 0x00000000u, 0x3f800001u, false},
    {"exp", 0xb3d6bf95u, 0x00000000u, 0x3f7ffffeu, false},
    {"exp", 0x3f000000u, 0x00000000u, 0x3fd3094cu, false},
    {"exp", 0x3f800000u, 0x00000000u, 0x402df854u, false},
    {"exp", 0x41200000u, 0x00000000u, 0x46ac14eeu, false},
    {"exp2", 0x42fe0000u, 0x00000000u, 0x7f000000u, false},
    {"exp2", 0x42ffffffu, 0x00000000u, 0x7f7fffa7u, false},
    {"exp2", 0xc2fc0000u, 0x00000000u, 0x00800000u, false},
    {"exp2", 0xc2fd0000u, 0x00000000u, 0x005a827au, false},
    {"exp2", 0xc30c4ccdu, 0x00000000u, 0x000001a0u, false},
    {"exp2", 0xc3150000u, 0x00000000u, 0x00000001u, false},
    {"exp2", 0x3e99999au, 0x00000000u, 0x3f9d9624u, false},
    {"exp2", 0x33d6bf95u, 0x00000000u, 0x3f800001u, false},
    {"exp2", 0xb3d6bf95u, 0x00000000u, 0x3f7fffffu, false},
    {"exp2", 0x41c00000u, 0x00000000u, 0x4b800000u, false},
    {"exp2", 0xc1c00000u, 0x00000000u, 0x33800000u, false},
    {"log", 0x3f7ffffdu, 0x00000000u, 0xb4400001u, false},
    {"log2", 0x3f7ffffdu, 0x00000000u, 0xb48a7fadu, false},
    {"log", 0x3f7ffffeu, 0x00000000u, 0xb4000001u, true},
    {"log2", 0x3f7ffffeu, 0x00000000u, 0xb438aa3cu, false},
    {"log", 0x3f7fffffu, 0x00000000u, 0xb3800000u, false},
    {"log2", 0x3f7fffffu, 0x00000000u, 0xb3b8aa3cu, false},
    {"log", 0x3f800001u, 0x00000000u, 0x33ffffffu, false},
    {"log2", 0x3f800001u, 0x00000000u, 0x3438aa3au, false},
    {"log", 0x3f800002u, 0x00000000u, 0x347ffffeu, false},
    {"log2", 0x3f800002u, 0x00000000u, 0x34b8aa3au, false},
    {"log", 0x3f800003u, 0x00000000u, 0x34bffffeu, false},
    {"log2", 0x3f800003u, 0x00000000u, 0x350a7fabu, false},
    {"log", 0x3f800064u, 0x00000000u, 0x3747ffb2u, false},
    {"log2", 0x3f800064u, 0x00000000u, 0x379044c6u, false},
    {"log", 0x00000001u, 0x00000000u, 0xc2ce8ed0u, false},
    {"log2", 0x00000001u, 0x00000000u, 0xc3150000u, false},
    {"log", 0x00800000u, 0x00000000u, 0xc2aeac50u, false},
    {"log2", 0x00800000u, 0x00000000u, 0xc2fc0000u, false},
    {"log", 0x7f7fffffu, 0x00000000u, 0x42b17218u, false},
    {"log2", 0x7f7fffffu, 0x00000000u, 0x43000000u, false},
    {"log", 0x40000000u, 0x00000000u, 0x3f317218u, false},
    {"log2", 0x40000000u, 0x00000000u, 0x3f800000u, false},
    {"log", 0x3f000000u, 0x00000000u, 0xbf317218u, false},
    {"log2", 0x3f000000u, 0x00000000u, 0xbf800000u, false},
    {"log", 0x41200000u, 0x00000000u, 0x40135d8eu, false},
    {"log2", 0x41200000u, 0x00000000u, 0x40549a78u, false},
    {"log", 0x44800000u, 0x00000000u, 0x40ddce9eu, false},
    {"log2", 0x44800000u, 0x00000000u, 0x41200000u, false},
    {"log", 0x3f3504f3u, 0x00000000u, 0xbeb17219u, false},
    {"log2", 0x3f3504f3u, 0x00000000u, 0xbf000000u, false},
    {"log", 0x3fb504f3u, 0x00000000u, 0x3eb17217u, false},
    {"log2", 0x3fb504f3u, 0x00000000u, 0x3effffffu, false},
    {"atan2", 0x3f800000u, 0x3f800000u, 0x3f490fdbu, false},
    {"atan2", 0x3f800000u, 0xbf800000u, 0x4016cbe4u, false},
    {"atan2", 0xbf800000u, 0xbf800000u, 0xc016cbe4u, false},
    {"atan2", 0xbf800000u, 0x3f800000u, 0xbf490fdbu, false},
    {"atan2", 0x00000000u, 0x3f800000u, 0x00000000u, false},
    {"atan2", 0x00000000u, 0xbf800000u, 0x40490fdbu, false},
    {"atan2", 0x3f800000u, 0x00000000u, 0x3fc90fdbu, false},
    {"atan2", 0xbf800000u, 0x00000000u, 0xbfc90fdbu, false},
    {"atan2", 0x0da24260u, 0xbf800000u, 0x40490fdbu, false},
    {"atan2", 0x8da24260u, 0xbf800000u, 0xc0490fdbu, false},
    {"atan2", 0x7f61b1e6u, 0x0da24260u, 0x3fc90fdbu, false},
    {"atan2", 0x00000001u, 0x00000001u, 0x3f490fdbu, false},
    {"atan2", 0xc0200000u, 0x3a83126fu, 0xbfc902bfu, false},
    {"atan2", 0x3a83126fu, 0xc0200000u, 0x4049094du, false},
    {"atan", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"atan", 0x3ed413cdu, 0x00000000u, 0x3ec90fdbu, false},
    {"atan", 0x3f800000u, 0x00000000u, 0x3f490fdbu, false},
    {"atan", 0x401a827au, 0x00000000u, 0x3f96cbe4u, false},
    {"atan", 0x501502f9u, 0x00000000u, 0x3fc90fdbu, false},
    {"atan", 0xff7fffffu, 0x00000000u, 0xbfc90fdbu, false},
    {"atan", 0x3d800000u, 0x00000000u, 0x3d7faadeu, false},
    {"asin", 0x3f7fffffu, 0x00000000u, 0x3fc9048au, false},
    {"acos", 0x3f7fffffu, 0x00000000u, 0x39b504f3u, false},
    {"asin", 0xbf7fffffu, 0x00000000u, 0xbfc9048au, false},
    {"acos", 0xbf7fffffu, 0x00000000u, 0x40490a32u, false},
    {"asin", 0x3f800000u, 0x00000000u, 0x3fc90fdbu, false},
    {"acos", 0x3f800000u, 0x00000000u, 0x00000000u, false},
    {"asin", 0xbf800000u, 0x00000000u, 0xbfc90fdbu, false},
    {"acos", 0xbf800000u, 0x00000000u, 0x40490fdbu, false},
    {"asin", 0x3f000000u, 0x00000000u, 0x3f060a92u, false},
    {"acos", 0x3f000000u, 0x00000000u, 0x3f860a92u, false},
    {"asin", 0xbf000000u, 0x00000000u, 0xbf060a92u, false},
    {"acos", 0xbf000000u, 0x00000000u, 0x40060a92u, false},
    {"asin", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"acos", 0x0da24260u, 0x00000000u, 0x3fc90fdbu, false},
    {"asin", 0x3f3504f3u, 0x00000000u, 0x3f490fdau, false},
    {"acos", 0x3f3504f3u, 0x00000000u, 0x3f490fdbu, false},
    {"sinh", 0x3f7fffffu, 0x00000000u, 0x3f966cfdu, false},
    {"cosh", 0x3f7fffffu, 0x00000000u, 0x3fc583aau, false},
    {"sinh", 0x3f800000u, 0x00000000u, 0x3f966cfeu, false},
    {"cosh", 0x3f800000u, 0x00000000u, 0x3fc583abu, false},
    {"sinh", 0x3f800001u, 0x00000000u, 0x3f966d00u, false},
    {"cosh", 0x3f800001u, 0x00000000u, 0x3fc583acu, false},
    {"sinh", 0xbf7fffffu, 0x00000000u, 0xbf966cfdu, false},
    {"cosh", 0xbf7fffffu, 0x00000000u, 0x3fc583aau, false},
    {"sinh", 0xbf800000u, 0x00000000u, 0xbf966cfeu, false},
    {"cosh", 0xbf800000u, 0x00000000u, 0x3fc583abu, false},
    {"sinh", 0x3727c5acu, 0x00000000u, 0x3727c5acu, false},
    {"cosh", 0x3727c5acu, 0x00000000u, 0x3f800000u, false},
    {"sinh", 0xb727c5acu, 0x00000000u, 0xb727c5acu, false},
    {"cosh", 0xb727c5acu, 0x00000000u, 0x3f800000u, false},
    {"sinh", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"cosh", 0x0da24260u, 0x00000000u, 0x3f800000u, false},
    {"sinh", 0x3e000000u, 0x00000000u, 0x3e005566u, false},
    {"cosh", 0x3e000000u, 0x00000000u, 0x3f810055u, false},
    {"sinh", 0x42b20000u, 0x00000000u, 0x7f28e166u, false},
    {"cosh", 0x42b20000u, 0x00000000u, 0x7f28e166u, false},
    {"sinh", 0x42b2d4fbu, 0x00000000u, 0x7f7fff6cu, false},
    {"cosh", 0x42b2d4fbu, 0x00000000u, 0x7f7fff6cu, false},
    {"sinh", 0xc2b2d4fbu, 0x00000000u, 0xff7fff6cu, false},
    {"cosh", 0xc2b2d4fbu, 0x00000000u, 0x7f7fff6cu, false},
    {"tanh", 0x3f7fffffu, 0x00000000u, 0x3f42f7d5u, false},
    {"tanh", 0x3f800000u, 0x00000000u, 0x3f42f7d6u, false},
    {"tanh", 0x3f800001u, 0x00000000u, 0x3f42f7d6u, false},
    {"tanh", 0xbf800000u, 0x00000000u, 0xbf42f7d6u, false},
    {"tanh", 0x3727c5acu, 0x00000000u, 0x3727c5acu, false},
    {"tanh", 0x0da24260u, 0x00000000u, 0x0da24260u, false},
    {"tanh", 0x41100000u, 0x00000000u, 0x3f7fffffu, false},
    {"tanh", 0x419fffffu, 0x00000000u, 0x3f800000u, false},
    {"tanh", 0x41a00000u, 0x00000000u, 0x3f800000u, false},
    {"tanh", 0x41a00001u, 0x00000000u, 0x3f800000u, false},
    {"tanh", 0xc1a00001u, 0x00000000u, 0xbf800000u, false},
    {"inverse_sqrt", 0x40800000u, 0x00000000u, 0x3f000000u, false},
    {"inverse_sqrt", 0x40000000u, 0x00000000u, 0x3f3504f3u, false},
    {"inverse_sqrt", 0x00000001u, 0x00000000u, 0x64b504f3u, false},
    {"inverse_sqrt", 0x7f7fffffu, 0x00000000u, 0x1f800000u, false},
    {"inverse_sqrt", 0x3e800000u, 0x00000000u, 0x40000000u, false},
    {"inverse_sqrt", 0x40400000u, 0x00000000u, 0x3f13cd3au, false},
    {"pow", 0x41200000u, 0x3e99999au, 0x3fff64c2u, false},
    {"pow", 0x40000000u, 0x3e99999au, 0x3f9d9624u, false},
    {"pow", 0x3f000000u, 0x42fdcccdu, 0x004497ebu, false},
    {"pow", 0x40000000u, 0x42ffcccdu, 0x7f6edb51u, false},
    {"pow", 0x3f800001u, 0x4b189680u, 0x4052d05eu, false},
    {"pow", 0x3f7fffffu, 0x4cbebc20u, 0x3b28ffa2u, false},
    {"pow", 0x7f7fffffu, 0x3f7fbe77u, 0x7f6a4401u, false},
    {"pow", 0x00000001u, 0x3c23d70au, 0x3eb64747u, false},
    {"pow", 0x40e00000u, 0xbe800000u, 0x3f1d62c2u, false},
    {"pow", 0x40000000u, 0xc314b333u, 0x00000001u, false},
    {"exp2", 0xc3160000u, 0x00000000u, 0x00000000u, false},
};

/// name, a half x, and the half nearest the exact value, the halves whose exact value lies nearest a midpoint
constexpr half_case k_half_cases[] = {
    {"sin", 0xb2b3u, 0xb2a7u},          {"sin", 0x32b3u, 0x32a7u},          {"sin", 0xdcb0u, 0x3bffu},
    {"sin", 0x5cb0u, 0xbbffu},          {"cos", 0xab7cu, 0x3bfdu},          {"cos", 0x2b7cu, 0x3bfdu},
    {"cos", 0xe052u, 0x3bfau},          {"cos", 0x6052u, 0x3bfau},          {"tan", 0xd5edu, 0xb911u},
    {"tan", 0x55edu, 0x3911u},          {"tan", 0xf74au, 0xc7e9u},          {"tan", 0x774au, 0x47e9u},
    {"asin", 0xb05eu, 0xb061u},         {"asin", 0x305eu, 0x3061u},         {"asin", 0xa9c4u, 0xa9c4u},
    {"asin", 0x29c4u, 0x29c4u},         {"acos", 0xacafu, 0x3e93u},         {"acos", 0x804bu, 0x3e49u},
    {"acos", 0xb874u, 0x4053u},         {"acos", 0x32bbu, 0x3d70u},         {"atan", 0xc66eu, 0xbdabu},
    {"atan", 0x466eu, 0x3dabu},         {"atan", 0xb2b5u, 0xb29du},         {"atan", 0x32b5u, 0x329du},
    {"sinh", 0xc758u, 0xe20au},         {"sinh", 0x4758u, 0x620au},         {"sinh", 0xc0f2u, 0xc5e3u},
    {"sinh", 0x40f2u, 0x45e3u},         {"cosh", 0xbdefu, 0x40a2u},         {"cosh", 0x3defu, 0x40a2u},
    {"cosh", 0xa800u, 0x3c01u},         {"cosh", 0x2800u, 0x3c01u},         {"tanh", 0xa745u, 0xa744u},
    {"tanh", 0x2745u, 0x2744u},         {"tanh", 0xbec4u, 0xbb79u},         {"tanh", 0x3ec4u, 0x3b79u},
    {"exp", 0x1f79u, 0x3c07u},          {"exp", 0x25cfu, 0x3c17u},          {"exp", 0xa954u, 0x3bacu},
    {"exp", 0x8c00u, 0x3c00u},          {"exp2", 0xce40u, 0x0000u},         {"exp2", 0x11c5u, 0x3c01u},
    {"exp2", 0xa86du, 0x3bd0u},         {"exp2", 0xb8a5u, 0x395au},         {"log", 0x305fu, 0xbff6u},
    {"log", 0x4131u, 0x3ba2u},          {"log", 0x1d78u, 0xc53bu},          {"log", 0x1935u, 0xc5f9u},
    {"log2", 0x3489u, 0xbf47u},         {"log2", 0x4089u, 0x3cb9u},         {"log2", 0x06a3u, 0xcaa2u},
    {"log2", 0x0aa3u, 0xca22u},         {"inverse_sqrt", 0x03ffu, 0x5801u}, {"inverse_sqrt", 0x0bfeu, 0x5401u},
    {"inverse_sqrt", 0x13feu, 0x5001u}, {"inverse_sqrt", 0x1bfeu, 0x4c01u},
};

/// The arity of builtin `name`: atan2 and pow take two arguments.
isize arity_of(cc::string_view name)
{
    return name == "atan2" || name == "pow" ? 2 : 1;
}

/// What the registry's `name` of `type` gives of `arguments`, rounded to `type` as F1 and the interpreter round it.
scalar evaluated(cc::string_view name, cc::string_view type, cc::span<scalar const> arguments)
{
    auto const& r = sgl::builtins::default_registry();
    cc::string_view const types[] = {type, type};
    cc::string_view const positional[] = {"", ""};
    auto const n = arity_of(name);
    auto const id = r.find_function(name, cc::span<cc::string_view const>(types, n),
                                    cc::span<cc::string_view const>(positional, n));
    REQUIRE(sgl::is_valid(id)).dump("name", name).dump("type", type);
    auto const& record = r.at(id);
    REQUIRE(record.evaluate != nullptr).dump("name", name);
    auto out = cc::vector<scalar>();
    record.evaluate(arguments, out);
    REQUIRE(out.size() == 1).dump("name", name);
    return out[0].narrowed_to(type == "half" ? value_kind::scalar_half : value_kind::scalar_float);
}
} // namespace

TEST("sgl builtins - a float transcendental is the float nearest its exact value at every hard case measured")
{
    for (auto const& c : k_float_cases)
    {
        scalar const arguments[] = {scalar::of(cc::bit_cast<f32>(c.x)), scalar::of(cc::bit_cast<f32>(c.y))};
        auto const got = evaluated(c.name, "float", cc::span<scalar const>(arguments, arity_of(c.name)));
        // within 0.5 + 2^-20 of a last place, so a value that close to a midpoint may round either way
        auto const is_allowed
            = got.bits == c.rounded || (c.is_near_midpoint && (got.bits == c.rounded + 1 || got.bits == c.rounded - 1));
        CHECK(is_allowed)
            .dump("name", c.name)
            .dump("x", cc::bit_cast<f32>(c.x))
            .dump("y", cc::bit_cast<f32>(c.y))
            .dump("want", cc::bit_cast<f32>(c.rounded))
            .dump("got", cc::bit_cast<f32>(got.bits));
    }
}

TEST("sgl builtins - a half transcendental rounds once from the f64, to the half nearest its exact value")
{
    // each exact value lies near a midpoint of two halves, several so near that a float on the way rounds them twice
    for (auto const& c : k_half_cases)
    {
        scalar const arguments[] = {scalar::of(sgl::builtins::impl::float_of_half_bits(c.x))};
        auto const got = evaluated(c.name, "half", arguments);
        CHECK(got.kind == value_kind::scalar_half).dump("name", c.name);
        CHECK(got.bits == c.rounded)
            .dump("name", c.name)
            .dump("x", sgl::builtins::impl::float_of_half_bits(c.x))
            .dump("want", sgl::builtins::impl::float_of_half_bits(c.rounded))
            .dump("got", sgl::builtins::impl::float_of_half_bits(got.bits));
    }
}

TEST("sgl builtins - sin and cos reduce exactly from 2^19 on, and by parts below, alike on either side of it")
{
    // Payne and Hanek's reduction against the parts of pi / 2, at the switch: both are within 2^-50 of the exact value
    namespace soft = sgl::builtins::impl;
    for (auto const bits : {0x48ffffffu, 0x49000000u, 0x49000001u})
    {
        auto const x = f64(cc::bit_cast<f32>(bits));
        // sin^2 + cos^2 is 1 to the last bits of an f64 wherever the reduction is right
        auto const s = soft::soft_sin(x);
        auto const c = soft::soft_cos(x);
        auto const one = s * s + c * c;
        CHECK(one > 1.0 - 0x1p-48).dump("x", x);
        CHECK(one < 1.0 + 0x1p-48).dump("x", x);
        // an odd function: the negated argument gives the negated sine and the same cosine, to the bit
        CHECK(soft::soft_sin(-x) == -s).dump("x", x);
        CHECK(soft::soft_cos(-x) == c).dump("x", x);
    }
}
