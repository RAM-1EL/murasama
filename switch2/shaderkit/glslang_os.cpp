// glslang's OS layer for the Switch 2: its only function prints debug memory counters (getrusage has no such
// fields on the console). glslang is built without OSDependent/Unix ("unknown platform").
namespace glslang {
void OS_DumpMemoryCounters() {}
}  // namespace glslang
