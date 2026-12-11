#include"../net-include/eventloop.h"
#include"../net-include/channel.h"
#include"../net-include/tcpconnection.h"
#include<sys/syscall.h>

namespace ne{

    //参数设置错误，抛出异常会返回false
    //while循环完成则返回true，包括0次循环
    bool eventloop::loop(){
        //进入前清掉上一轮遗留的pid，避免残留
        loop_thread_pid.store(-1, std::memory_order_release);
        if(!ep.is_valid() || epoll_wait_size == 0) return false;
        //记录loop线程pid，供is_in_loop判断；获取失败直接返回
        pid_t pid = static_cast<pid_t>(syscall(SYS_gettid));
        if(pid == -1) return false;
        loop_thread_pid.store(pid, std::memory_order_release);
        //超时服务已启动则武装timerfd（start()内部就是set_timer），失败直接返回
        if(is_connection_timeout_service_running() && tim_->start() == -1){
            loop_thread_pid.store(-1, std::memory_order_release);
            return false;
        }
        //启动loop
        set_looping(true);
        std::unique_ptr<epoll_event[]> evs;
        const int maxsize = epoll_wait_size;
        int actual_size = epoll_wait_size;
        try{
            evs = std::make_unique<epoll_event[]>(maxsize);
        }
        catch(std::exception& ex){
            //补充错误输出
            loop_thread_pid.store(-1, std::memory_order_release);
            return false;
        }
        int res = 0;
        channel* tmp = nullptr;
        
        //actual_size必须小于maxsize
        while(get_looping()){
            res = ep.epoll_wait(evs.get(), actual_size, epoll_wait_time);
            if(res > 0){
                for(size_t i = 0; i < res; i++){
                    tmp = static_cast<channel*>(evs[i].data.ptr);
                    if(!tmp) continue;
                    tmp->set_revents(evs[i].events);
                    //单个channel的回调异常不能拖垮整个loop
                    try{
                        tmp->handling();
                    }
                    catch(std::exception& ex){
                        fprintf(stderr, "eventloop::loop : handling抛出异常\n");
                        fprintf(stderr, "%s\n", ex.what());
                    }
                    catch(...){
                        fprintf(stderr, "eventloop::loop : handling抛出非标准异常\n");
                    }
                }
            }
            else if(res == -1){
                //EINTR可恢复；其它错误无法恢复，直接退出
                if(errno == EINTR) continue;
                fprintf(stderr, "eventloop::loop : epoll_wait失败, errno=%d\n", errno);
                loop_thread_pid.store(-1, std::memory_order_release);
                return false;
            }
            else if(res == 0){
                //正常超时，继续
                continue;
            }
        }
        //退出loop，恢复为未运行
        loop_thread_pid.store(-1, std::memory_order_release);
        return true;
    }

    void eventloop::set_looping(bool flag){
        looping.store(flag, std::memory_order_release);
    }

    void eventloop::set_epoll_wait_size(size_t siz){
        epoll_wait_size = siz;
    }

    size_t eventloop::get_epoll_wait_size()const{
        return epoll_wait_size;
    }

    void eventloop::set_epoll_wait_time(int time){
        epoll_wait_time = time;
    }

    int eventloop::get_epoll_wait_time()const{
        return epoll_wait_time;
    }
    
    //失败返回 -1， 成功返回 0
    //加入epoll和map对应的channel
    //完全回滚,成功后不能重复执行，重复执行会返回-1
    //失败原因  1,参数错误（ptr == nullptr, fd不存在或已经加入epoll），
    //2,epoll::epoll_ctl失败
    //3，map::insert抛出异常
    //成功的话channel的loop指针要同步
    int eventloop::add_channel(int fd, channel* ptr){
        if(!ptr || ptr->fd() != fd || fd == -1) return -1;
        //channel已属于其它eventloop，拒绝（避免静默过户）
        if(ptr->get_loop() && ptr->get_loop() != this) return -1;

        epoll_event ev;
        ev.events = ptr->get_events();
        ev.data.ptr = ptr;
        std::pair<std::map<int, channel*>::iterator, bool> par;
        try{
            par = map.insert({fd, ptr});
        }
        catch(std::exception& ex){           
            //输出错误信息
            return -1;
        }
        //fd已经存在
        if(!par.second) return -1;

        int res = ep.epoll_ctl(EPOLL_CTL_ADD, fd, &ev);
        if(res == -1){
            map.erase(fd);
            return -1;
        }
        ptr->set_loop(this);
        //注意：超时任务只应挂在“连接类”channel上。
        //waker/timer/listen这类内部channel必须在超时服务置位前加入epoll，
        //否则会给它们挂上无意义的closing任务（目前靠启动顺序保证）
        size_t id = 0;
        if(timeout_service_running.load(std::memory_order_acquire)) 
            if(tim_->add_task(ptr->get_closing_call_back(), id))
                ptr->set_time_pos(id);
        return 0;
    }
    
    //失败返回 -1， 成功返回 0
    //删除epoll和map对应的channel
    //失败原因  1,fd不存在或者不存在于eventloop，2,epoll::epoll_ctl失败等等
    //如果成功，状态会同步到对应channel
    //待完善
    int eventloop::remove_channel(int fd){
        int res = ep.epoll_ctl(EPOLL_CTL_DEL, fd, nullptr);
        if(res == -1)return -1;
        auto it = map.find(fd);
        if(it != map.end()){
            it->second->set_loop(nullptr);
            if(timeout_service_running.load(std::memory_order_acquire))
                tim_->delete_task(it->second->get_time_pos());
        }
        map.erase(fd);

        return 0;

    }
    
    //失败返回 -1， 成功返回 0
    //更新epoll和eventloop::map
    //失败原因  1,ptr == nullptr，2,epoll::epoll_ctl失败
    int eventloop::update_channel(int fd, channel* ptr){
        if(!ptr) return -1;
        epoll_event ev;
        ev.events = ptr->get_events();
        ev.data.ptr = ptr;
        return ep.epoll_ctl(EPOLL_CTL_MOD, fd, &ev);
    }

    void eventloop::quit(){
        looping.store(false, std::memory_order_release);
    }

    bool eventloop::get_looping()const noexcept{
        return looping.load(std::memory_order_acquire);
    }

    //当前线程是否是loop线程
    bool eventloop::is_in_loop()const{
        pid_t pid = static_cast<pid_t>(syscall(SYS_gettid));
        if(pid == -1) return false;
        return loop_thread_pid.load(std::memory_order_acquire) == pid;
    }

    //获取loop线程的pid（未运行loop时返回-1）
    pid_t eventloop::get_loop_thread()const{
        return loop_thread_pid.load(std::memory_order_acquire);
    }

    //把任务放入异步队列并唤醒loop（任意线程可调用）
    bool eventloop::enqueue(const call_back& op){
        if(!con_) return false;
        if(!con_->push(op)) return false;
        //唤醒loop；失败不影响任务已在队列中
        if(wa_ && wa_->is_valid() && wa_->wakeup() == -1){
            fprintf(stderr, "eventloop::enqueue : wakeup失败\n");
        }
        return true;
    }

    //把单个连接投递到本loop（任意线程可调用；不抛异常）
    //失败=未入队（不会留下半个），成功后才唤醒
    bool eventloop::add_pending_connection(const std::shared_ptr<tcpconnection>& con){
        try{
            if(!con || !pending_) return false;
            if(!pending_->push(con)) return false;
            //唤醒loop执行加入epoll；唤醒失败不影响连接已在队列中
            if(wa_ && wa_->is_valid() && wa_->wakeup() == -1){
                fprintf(stderr, "eventloop::add_pending_connection : wakeup失败\n");
            }
            return true;
        }
        catch(std::exception& ex){
            fprintf(stderr, "eventloop::add_pending_connection : 抛出异常\n");
            fprintf(stderr, "%s\n", ex.what());
            return false;
        }
        catch(...){
            fprintf(stderr, "eventloop::add_pending_connection : 抛出非标准异常\n");
            return false;
        }
    }

    //批量投递连接（任意线程可调用；不抛异常）
    //push_all一次加锁整批加入，失败会回滚本次已加入的部分，再唤醒一次
    bool eventloop::add_pending_connections(const std::vector<std::shared_ptr<tcpconnection>>& cons){
        try{
            if(!pending_ || cons.empty()) return false;
            if(!pending_->push_all(cons)) return false;
            if(wa_ && wa_->is_valid() && wa_->wakeup() == -1){
                fprintf(stderr, "eventloop::add_pending_connections : wakeup失败\n");
            }
            return true;
        }
        catch(std::exception& ex){
            fprintf(stderr, "eventloop::add_pending_connections : 抛出异常\n");
            fprintf(stderr, "%s\n", ex.what());
            return false;
        }
        catch(...){
            fprintf(stderr, "eventloop::add_pending_connections : 抛出非标准异常\n");
            return false;
        }
    }

    eventloop::eventloop()
        : ep(false),
        wa_(std::make_unique<waker>(false)),
        tim_(std::make_unique<time_wheel_timer>(s_num, false)),
        event_service_running(false),
        timeout_service_running(false),
        async_service_running(false){
        
        

    }

    /*废弃函数
    eventloop::eventloop(epoll&& ep)
        : ep(std::move(ep)),
        wa_(std::make_unique<waker>()),
        tim_(std::make_unique<time_wheel_timer>(s_num)){
        
    }
    eventloop::eventloop(bool run)
        : ep(run),
        wa_(std::make_unique<waker>(run)),
        tim_(std::make_unique<time_wheel_timer>(s_num, run)){

    }
    */

    //tim_有没有效果不影响加入op并且获取唯一的id
    bool eventloop::add_task_to_time_wheel_timer(const call_back& op, size_t& id){
        return tim_->add_task(op, id);
    }

    // 返回false代表enable—read失败，导致完全回滚
    bool eventloop::init_waker(){
        if(wa_->enable_wakeupfd_read() == -1) return false;
        wa_->set_uppercb([this](){waker_uppercb_handle();});
        return true;
    }

    //返回false代表enable—read失败，导致完全回滚
    bool eventloop::init_time_wheel_timer(){
        if(tim_->enable_timerfd_read() == -1) return false;
        tim_->set_uppercb([this](){time_wheel_timer_uppercb_handle();});
        return true;
    }

    eventloop::eventloop(init_state sta)
        : eventloop(){
        switch (sta){
            case init_state::start_all_svc:
                //事件服务必须最先启动：它负责合法化epoll，
                //后面两个服务都要把channel加入epoll，依赖epfd有效
                if(!start_event_handle_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_event_handle_service失败");
                if(!start_async_info_delivery_service(std::make_unique<con::global_lock_queue<call_back>>()))
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_async_info_delivery_service失败");
                if(!start_connection_timeout_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_connection_timeout_service失败");
                break;
            case init_state::start_event_svc:
                if(!start_event_handle_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_event_handle_service失败");
                break;
            case init_state::start_async_svc:
                //async服务要把waker的channel加入epoll，先起事件服务合法化epfd
                if(!start_event_handle_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_event_handle_service失败");
                if(!start_async_info_delivery_service(std::make_unique<con::global_lock_queue<call_back>>()))
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_async_info_delivery_service失败");
                break;
            case init_state::start_timeout_svc:
                //timeout服务要把timer的channel加入epoll，先起事件服务合法化epfd
                if(!start_event_handle_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_event_handle_service失败");
                if(!start_connection_timeout_service())
                    throw std::runtime_error("eventloop::eventloop(init_state sta) : start_connection_timeout_service失败");
                break;
            default:
                throw std::invalid_argument("eventloop::eventloop(init_state sta) : sta参数错误");
        }
    
    }

    eventloop::~eventloop(){

    }

    bool eventloop::is_valid()const{
        return ep.is_valid();
    }

    bool eventloop::legalize_epoll(){
        if(is_valid()) return true;
        ep.epoll_create();
        return ep.is_valid();
    }

    bool eventloop::is_waker_valid()const{
        return wa_->is_valid();
    }

    bool eventloop::is_time_wheel_timer_valid()const{
        return tim_->is_valid();
    }

    bool eventloop::legalize_waker(){
        return wa_->legalize_waker();
    }

    bool eventloop::legalize_time_wheel_timer(){
        return tim_->legalize_timer();
    }

    int eventloop::add_waker_channel(){
        return add_channel(wa_->get_fd(), wa_->get_channel());
    }

    int eventloop::add_time_wheel_timer_channel(){
        return add_channel(tim_->get_fd(), tim_->get_channel());
    }

/* 废弃函数
    bool eventloop::time_wheel_timer_initialize(){
        //
    }

    bool eventloop::waker_initialize(){
        wa_->set_default_wakingup();
        wa_->enable_wakeupfd_read();
        wa_->set_uppercb([this](){waker_uppercb_handle();});
    }


    bool eventloop::add_waker(){
        if(wa_) return true;
        wa_ = std::make_unique<waker>(true);
        wa_->set_default_wakingup();
        wa_->enable_wakeupfd_read();
        wa_->set_uppercb([this](){waker_uppercb_handle();});
        if(!ep.is_valid()) return true;
        int flag = add_channel(wa_->get_fd(), wa_->get_channel());
        if(flag == 0) return true;
        wa_.reset();
        return false;
    }

*/

    //正常不会失败
    //如果已经有容器了，就直接传nullptr，也会返回true
    bool eventloop::legalize_con(std::unique_ptr<con::global_lock_queue<call_back>>&& con){
        if(con_) return true;
        if(!con) return false;
        con_ = std::move(con);
        return true;
    }

    //创建待加入连接队列（属于异步服务）
    bool eventloop::legalize_pending(){
        if(pending_) return true;
        try{
            pending_ = std::make_unique<con::global_lock_queue<std::shared_ptr<tcpconnection>>>();
        }
        catch(std::exception& ex){
            fprintf(stderr, "eventloop::legalize_pending : 创建队列抛出异常\n");
            fprintf(stderr, "%s\n", ex.what());
            return false;
        }
        return true;
    }

    bool eventloop::is_con_valid()const{
        return con_ != nullptr;
    }

    bool eventloop::is_pending_valid()const{
        return pending_ != nullptr;
    }

    bool eventloop::init_con(){
        //暂无实现
        return true;
    }

    //中途创建的资源不会回滚
    //返回false代表存在未成功的操作，但不回滚，需要重新调用该函数
    //返回true代表全部成功
    bool eventloop::start_async_info_delivery_service(std::unique_ptr<con::global_lock_queue<call_back>>&& con){
        //已在运行则直接返回true（幂等）
        if(is_async_info_delivery_service_running()) return true;
        if(!legalize_con(std::move(con)) || !legalize_waker()) return false;
        //待加入连接队列与异步服务同生命周期：服务启动时创建
        if(!legalize_pending()) return false;
        if(!init_con() || !init_waker()) return false;
        if(add_waker_channel() != 0) return false;  
        async_service_running.store(true, std::memory_order_release);     
        return true;
    }

    //中途创建的资源不会回滚
    //返回false代表存在未成功的操作，但不回滚，需要重新调用该函数
    //返回true代表全部成功
    bool eventloop::start_connection_timeout_service(){
        //已在运行则直接返回true（幂等）
        if(is_connection_timeout_service_running()) return true;
        if(!legalize_time_wheel_timer()) return false;
        if(!init_time_wheel_timer()) return false;
        if(add_time_wheel_timer_channel() != 0) return false;
        timeout_service_running.store(true, std::memory_order_release);
        return true;
    }

    void eventloop::waker_uppercb_handle(){
        //先处理跨线程投递进来的连接：全部取出，逐个加入本loop
        if(pending_){
            std::deque<std::shared_ptr<tcpconnection>> cons;
            pending_->take_all(cons);
            size_t keep = 0;
            for(size_t i = 0; i < cons.size(); ++i){
                auto& con = cons[i];
                bool handled = false;
                if(!con || !con->is_valid()){
                    //无效连接直接丢弃（视作已处理）
                    handled = true;
                }
                else{
                    channel* ch = con->get_channel();
                    if(!ch || ch->get_loop()){
                        //channel无效或已经在某个loop里，不再重复添加
                        handled = true;
                    }
                    else if(add_channel(con->get_fd(), ch) == 0){
                        handled = true;
                    }
                }
                if(!handled){
                    //失败项前移保留，最后统一放回队列
                    if(keep != i) cons[keep] = std::move(con);
                    ++keep;
                }
            }
            //收缩只销毁尾部、不分配；放回用swap，不会失败
            cons.resize(keep);
            if(!cons.empty()) pending_->put_back(cons);
        }
        //再执行异步队列里的任务
        if(!con_) return;
        std::deque<call_back> rec;
        con_->take_all(rec);
        //逐个执行并隔离异常，避免一个任务失败影响后面的任务
        for(auto& t : rec){
            try{
                if(t) t();
            }
            catch(std::exception& ex){
                fprintf(stderr, "eventloop::waker_uppercb_handle : 任务抛出异常\n");
                fprintf(stderr, "%s\n", ex.what());
            }
            catch(...){
                fprintf(stderr, "eventloop::waker_uppercb_handle : 任务抛出非标准异常\n");
            }
        }
    }

    void eventloop::time_wheel_timer_uppercb_handle(){
        //暂无实现
    }

    bool eventloop::start_event_handle_service(){
        if(is_event_handle_service_running()) return true;
        if(!legalize_epoll()) return false;
        if(!init_epoll()) return false;
        if(add_epoll() != 0) return false;
        event_service_running.store(true, std::memory_order_release);
        return true;
    }

    bool eventloop::is_async_info_delivery_service_running()const{
        return async_service_running.load(std::memory_order_acquire);
    }

    bool eventloop::is_connection_timeout_service_running()const{
        return timeout_service_running.load(std::memory_order_acquire);
    }

    bool eventloop::is_event_handle_service_running()const{
        return event_service_running.load(std::memory_order_acquire);
    }

    int eventloop::add_epoll(){
        //暂无实现
        return 0;
    }

    bool eventloop::init_epoll(){
        //暂无实现
        return true;
    }
}