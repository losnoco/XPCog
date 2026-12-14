# No transport of its own: requests go through core's (net/HttpTransport.hpp),
# libcurl or the platform's.
xpcog_add_codec(
    NAME     httpsource
    REGISTER xpcog_register_httpsource
    SOURCES  HttpSource.cpp IcyDemux.cpp StreamBuffer.cpp
    DEPS     xpcog-codec-common
)
