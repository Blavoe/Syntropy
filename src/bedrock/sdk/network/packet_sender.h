#pragma once
class Packet;
class PacketSender { public:
    virtual ~PacketSender();
    virtual void send(Packet* packet);
};
