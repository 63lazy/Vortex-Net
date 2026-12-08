#pragma once
#include <Vortex-Net/Callbacks.h>
#include <Vortex-Net/InetAddress.h>
#include <Vortex-Net/EventLoop.h>
#include <map>
#include <vector>
#include <mutex>
#include <atomic>
#include <memory>
#include <Vortex-Net/Proxy/Common/ServerNode.h>
class Selector{
public:
    using ServerNodeList=std::vector<std::shared_ptr<ServerNode>>;
    Selector(EventLoop *loop):loop_(loop), serverGroup_(std::make_shared<ServerNodeList>()), ring_(std::make_shared<std::map<size_t, InetAddress>>()) {}
    void addNode(const std::shared_ptr<ServerNode> node);
    void removeNode(const std::shared_ptr<ServerNode> node);
    //加权轮询
    InetAddress getNextServer();
    //一致性哈希
    InetAddress getNextServer(const std::string& key);
private:
    EventLoop *loop_;
    //所有读写都必须持有 mutex_
    std::shared_ptr<ServerNodeList> serverGroup_;
    std::mutex mutex_;
    static std::atomic_int total_weight;
    static std::atomic_int failed_requests;

    //哈希环（写时复制：读者在锁外持有快照，写者发现 use_count()>1 时先克隆再改）
    std::shared_ptr<std::map<size_t, InetAddress>> ring_;

    const int kVirtualNodes = 100;
};