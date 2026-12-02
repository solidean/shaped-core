// A struct copied whole out of a constant buffer between two short-circuits, and read in the second one's right operand.
// Each macro changes one ingredient; the defaults are the failing shader, which run.py's matrix varies.

#ifndef LEFT
#define LEFT 0 // 0: kind == 3 || kind == 8; 1: kind == 3, no short-circuit; 2: or(kind == 3, kind == 8)
#endif
#ifndef COPY
#define COPY 0 // 0: the struct copied whole; 1: its member read in place; 2: its member copied alone
#endif
#ifndef COPY_FIRST
#define COPY_FIRST 0 // 1: the copy ahead of the first short-circuit
#endif
#ifndef RIGHT
#define RIGHT 0 // 0: selected && copy.mode > 0; 1: and(selected, ...); 2: selected || ...
#endif
#ifndef SOURCE
#define SOURCE 0 // 0: ConstantBuffer<Settings>; 1: a cbuffer block holding a Settings; 2: a StructuredBuffer<Settings>
#endif

struct Settings
{
    int mode;
};

#if SOURCE == 0
ConstantBuffer<Settings> settings : register(b0);
#define FROM settings
#elif SOURCE == 1
cbuffer Block : register(b0)
{
    Settings block_settings;
};
#define FROM block_settings
#else
StructuredBuffer<Settings> all_settings : register(t0);
#define FROM all_settings[0]
#endif

float4 main(uint kind : KIND) : SV_Target
{
#if COPY_FIRST
    Settings copy = FROM;
#endif
#if LEFT == 0
    bool selected = kind == 3 || kind == 8;
#elif LEFT == 1
    bool selected = kind == 3;
#else
    bool selected = or(kind == 3, kind == 8);
#endif
#if COPY == 0
  #if !COPY_FIRST
    Settings copy = FROM;
  #endif
    #define MODE copy.mode
#elif COPY == 1
    #define MODE FROM.mode
#else
    int mode = FROM.mode;
    #define MODE mode
#endif
#if RIGHT == 0
    return selected && MODE > 0;
#elif RIGHT == 1
    return and(selected, MODE > 0);
#else
    return selected || MODE > 0;
#endif
}
