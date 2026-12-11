// The player's executable, which is four lines of C++ around a Rust library.
//
// That way round, rather than a Rust binary linking C++, because of who knows
// what: the engine, the codecs and the two dozen libraries vcpkg builds for
// them are CMake targets with CMake's idea of a link line, and cargo would have
// to be taught all of it. Linked from here, the interface is one more static
// library on a line CMake was already writing.

extern "C" int xpcog_gpui_main(int argc, const char* const* argv);

int main(int argc, char** argv) { return xpcog_gpui_main(argc, argv); }
