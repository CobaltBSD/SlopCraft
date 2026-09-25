/* profiler.h - net.minecraft.profiler.Profiler: named, nested timing sections, only recorded while profilingEnabled
 * (the Shift+F3 pie chart turns it on). Section paths are the vanilla ones ("root.gameRenderer.level.center.sky"),
 * so Minecraft.displayDebugInfo's pie and its 0-9 navigation read the same as in the Java client. */
#ifndef SC_PROFILER_H
#define SC_PROFILER_H

extern int prof_enabled;              /* Profiler.profilingEnabled */

void prof_start_(const char *name);
void prof_end_(void);
/* startSection / endSection / endStartSection: a single branch when the profiler is off */
#define prof_start(name)     do { if (prof_enabled) prof_start_(name); } while (0)
#define prof_end()           do { if (prof_enabled) prof_end_(); } while (0)
#define prof_end_start(name) do { if (prof_enabled) { prof_end_(); prof_start_(name); } } while (0)

void prof_clear(void);                /* Profiler.clearProfiling */

/* SC_PROFDUMP=SECONDS: keep the profiler recording without the pie chart on screen, and log the whole section
 * tree every SECONDS seconds. The pie answers "what is this frame spending its time on", but only while it is
 * drawn - which rules it out for a scripted benchmark run, and makes it cost the GUI it is measuring. Returns
 * non-zero when the variable is set, which is what stops gui_profiler_frame turning the recording off again. */
int prof_forced(void);

/* Profiler.Result */
typedef struct { char name[128]; double use_percentage, total_use_percentage; } ProfResult;
/* Profiler.getProfilingData: out[0] is the section itself (100%), then its children sorted by share, plus
 * "unspecified" for time not inside any child. Also decays every entry by 999/1000, as vanilla does.
 * Returns the count (0 while profiling is off). */
int prof_get_data(const char *section, ProfResult *out, int max);
int prof_result_color(const ProfResult *r);   /* Profiler.Result.getColor */

#endif
