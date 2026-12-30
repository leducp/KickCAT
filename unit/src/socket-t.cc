#include "mocks/Sockets.h"

#include "kickcat/SocketNull.h"

using namespace kickcat;

TEST(SoketNull, it_does_nothing)
{
    SocketNull socket;
    socket.open("");
    socket.close();
    ASSERT_EQ(0,  socket.read(nullptr, 0));
    ASSERT_EQ(-ENODEV, socket.write(nullptr, 42));
}


TEST(DiagSocket, index_rolling)
{
    MockDiagSocket socket;

    for (int i = 1; i < UINT16_MAX; ++i)
    {
        uint16_t index = socket.nextIndex();
        ASSERT_LT(index, mailbox::GATEWAY_MAX_REQUEST);
    }
}


#ifndef _WIN32 // there it needs the DLL of Npcap at load
TEST(NetworkInterface, format_gives_the_name_and_the_description)
{
    ASSERT_EQ("eth0 (Intel I210)", (NetworkInterface{"eth0", "Intel I210"}.format()));
}
#endif
