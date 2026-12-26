// libwayland 1.26 never frees a wl_surface that is destroyed while an event that
// names it is still waiting. Tests that destroy windows inside of events add this
// file, so that the leak checker does not mention it.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" [[gnu::visibility("default")]] const char *__lsan_default_suppressions();
extern "C" const char *__lsan_default_suppressions() {
    return "leak:wl_compositor_create_surface";
}
// NOLINTEND(bugprone-reserved-identifier)
