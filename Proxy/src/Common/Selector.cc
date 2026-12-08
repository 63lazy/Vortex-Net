#include "Selector.h"
#include <Vortex-Net/EventLoop.h>
#include <Vortex-Net/logger.h>

std::atomic_int Selector::total_weight=0;
std::atomic_int Selector::failed_requests=0;
void Selector::addNode(const std::shared_ptr<ServerNode> node){
    //虚拟节点哈希与共享状态无关，先在锁外算好，缩短临界区
    std::string ip_port=node->getAddr().toIpPort();
    std::vector<size_t> partitions;
    partitions.reserve(kVirtualNodes);
    for(int i=0;i<kVirtualNodes;i++){
        std::string vnode_name = ip_port + "#" + std::to_string(i);
        partitions.emplace_back(std::hash<std::string>{}(vnode_name));
    }

    //修改节点必须加锁防止重入
    std::unique_lock<std::mutex> lock(mutex_);
    //serverGroup_ 的所有读者（getNextServer）都在 mutex_ 内访问，
    //因此这里可以直接原地修改，无需写时复制
    serverGroup_->emplace_back(node);

    //ring_ 的读者在锁外持有快照，写前必须先克隆
    if(ring_.use_count() > 1){
        ring_.reset(new std::map<size_t, InetAddress>(*ring_));
    }
    //快速挂载一致性哈希虚拟节点
    //虚拟节点数可以根据权重进行调整
    for(size_t partition : partitions){
        (*ring_)[partition]=node->getAddr();
    }
}   
void Selector::removeNode(const std::shared_ptr<ServerNode> node){
    //同样先在锁外算好虚拟节点哈希
    std::string ip_port=node->getAddr().toIpPort();
    std::vector<size_t> partitions;
    partitions.reserve(kVirtualNodes);
    for(int i=0;i<kVirtualNodes;i++){
        std::string vnode_name = ip_port + "#" + std::to_string(i);
        partitions.emplace_back(std::hash<std::string>{}(vnode_name));
    }

    std::unique_lock<std::mutex> lock(mutex_);
    auto &nodes=*serverGroup_;
    nodes.erase(std::remove(nodes.begin(),nodes.end(),node),nodes.end());

    if(ring_.use_count() > 1){
        ring_.reset(new std::map<size_t, InetAddress>(*ring_));
    }
    for(size_t partition : partitions){
       (*ring_).erase(partition);
    }
}
InetAddress Selector::getNextServer(){
    //SWRR 需要读取并更新 current_weight_，这是 ServerNode 上的共享可变状态，
    //而 Selector 会被多个 IO 线程共享（事件循环线程池），不能假定线程独占。
    //因此整段选路必须在锁内完成，保证累加→比较→扣减的一致性。
    std::unique_lock<std::mutex> lock(mutex_);
    auto& nodes = *serverGroup_;

    //集群组中没有服务器
    if(nodes.empty()) 
    {
        LOG_ERROR("No available backend servers!");
        failed_requests++;
        return InetAddress(0,"0.0.0.0");
    }
    //统计活着的节点比例
    int alive_count = 0;
    for(const auto& node : nodes) {
        if(node->isAlive()) alive_count++;
    }
    //判定是否触发 Panic Mode
    //如果活着的节点太少，说明 HealthChecker 可能失真，强制“全量复活”
    bool panic_mode = (alive_count * 100 / nodes.size()) < 20;

    ServerNode* best = nullptr;
    int total = 0;
    for (auto& node : nodes) {
        if (!node->isAlive()&&!panic_mode) continue;
        
        node->current_weight_ += node->getWeight();
        total += node->getWeight();

        if (!best || node->current_weight_ > best->current_weight_) {
            best = &(*node);
        }
    }
    if (best) {
        best->current_weight_ -= total;
        return best->getAddr();
    }
    //服务器全都挂掉了
    else{
        LOG_ERROR("No alived backend servers!");
        return InetAddress(0,"0.0.0.0");
    }
}
//一致性哈希算法
InetAddress Selector::getNextServer(const std::string& key){
    std::shared_ptr<std::map<size_t, InetAddress>> ring;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        ring=ring_;
    }
    if(ring->empty()){
        return InetAddress(0,"0.0.0.0");
    }
    size_t hash_val = std::hash<std::string>{}(key);

    auto it=ring->lower_bound(hash_val);
    if(it==ring->end()){
        it=ring->begin();
    }
    return it->second;
}