#include "ConnectionPool.h"
#include "RemoteClient.h"
#include <Vortex-Net/InetAddress.h>
#include <Vortex-Net/Callbacks.h>

ConnectionPool::ConnectionPool(EventLoop *loop)
    : loop_(loop)
{}

ConnectionPool::RemoteClientPtr ConnectionPool::borrowConnection(const std::string &targetNode)
{
    auto it = idle_map_.find(targetNode);
    if (it != idle_map_.end() && !it->second.empty())
    {
        // 有空闲连接，从vector尾部弹出
        RemoteClientPtr client = std::move(it->second.back());
        it->second.pop_back();
        client->setbusy();
        return client;
    }

    // 没有空闲连接，检查该后端节点的总连接数（空闲+忙）是否已达上限
    size_t count = active_count_[targetNode];
    if (count >= max_conns_)
    {
        // 已达上限，拒绝新建，由调用方回 503
        return nullptr;
    }

    // 未达上限，同步预占 +1，避免异步建连窗口内超建
    active_count_[targetNode] = count + 1;

    // 创建新的RemoteClient
    // 从targetNode解析ip和port，格式: "ip:port"
    size_t colonPos = targetNode.rfind(':');
    std::string ip = "127.0.0.1";
    uint16_t port = 0;
    if (colonPos != std::string::npos)
    {
        ip = targetNode.substr(0, colonPos);
        port = static_cast<uint16_t>(std::stoi(targetNode.substr(colonPos + 1)));
    }

    InetAddress serverAddr(port, ip);
    auto client = std::make_shared<RemoteClient>(loop_, serverAddr, targetNode);

    //直接捕获this 连接池是thread_local的 只要线程还在就不会被销毁
    client->setErrorCallback([this,targetNode](const std::shared_ptr<RemoteClient>& removeptr){
        auto it = this->idle_map_.find(targetNode);
        //如果该连接正在忙 也就是RemoteClient不在连接池里 用std::erase可以实现优雅删除
        if(it!=this->idle_map_.end()){
            std::erase(it->second,removeptr);
        }
        // 连接销毁（建连失败/异常断开/主动老化），回收预占的计数
        auto cnt = this->active_count_.find(targetNode);
        if(cnt != this->active_count_.end() && cnt->second > 0){
            --cnt->second;
        }
    });
    client->setReturnCallback([this,targetNode](const std::shared_ptr<RemoteClient>& returnptr){
        this->returnConnection(targetNode,returnptr);
    });
    client->connect();  // 发起向后端服务器的连接
    client->setbusy();
    LOG_INFO("Borrow Connection success");
    return client;
}

void ConnectionPool::returnConnection(const std::string& targetAddr,
                                       const ConnectionPool::RemoteClientPtr& remoteClient)
{
    remoteClient->unbind();
    remoteClient->setUnbusy();
    remoteClient->clearPendingBuffer();

    //连接总数已在borrow阶段受限（active_count_ <= max_conns_），
    //空闲数天然<=总数<= max_conns_，此处归还总是放回空闲池，无需再裁剪
    auto &vec = idle_map_[targetAddr];
    vec.push_back(remoteClient);
}
