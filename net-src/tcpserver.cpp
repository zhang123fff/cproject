#include"../net-include/tcpserver.h"

namespace ne{

    /*
        tcpserver成员private

            size_t thread_num;
            std::unique_ptr<acceptor> acc_;
            std::map<int, std::shared_ptr<tcpconnection>> cons_;
            std::map<int, std::shared_ptr<eventloop>> loops;   //0=主loop(acceptor)
            tool::threadpool po_;

            tcpserver的状态------初始态-->资源态-->运行态,必须按照顺序变化
    */


    //处于初始态
    tcpserver::tcpserver()
        : tcpserver(addr("localhost", DEFAULT_PORT_NUM, FA_, SOCK_STREAM), DEFAULT_THREAD_SIZE, false){

    }

    //成功则处于运行态（默认监听地址）
    tcpserver::tcpserver(size_t thread_num, bool running)
        : tcpserver(addr("localhost", DEFAULT_PORT_NUM, FA_, SOCK_STREAM), thread_num, running){

    }

    //指定监听地址（ip+port+family+proto）
    //成功则处于运行态
    tcpserver::tcpserver(const addr& ad, size_t thread_num, bool running)
        : thread_num(thread_num),
        ad_(ad),
        po_(thread_num + 1),   //thread_num个子loop + 1个acceptor loop
        state(server_state::init_state){
        
        if(!running) return;
        if(!run()) throw std::runtime_error("tcpserver::tcpserver(const addr& ad, size_t thread_num, bool running) : run()失败");

    }

    //析构：若还在运行先stop，再cleanup
    tcpserver::~tcpserver(){
        if(is_running_state()) stop();
        cleanup();
    }

    //获取资源：eventloop对象、acceptor、监听socket（只bind，不listen、不加入loop）
    bool tcpserver::create_all_resource(){
        if(is_unknown_state()) return false;
        if(!is_init_state()) return true;

        socket* tmp = nullptr;
        try{
            //0号是主loop（acceptor），1..thread_num是子loop
            for(size_t i = 0; i <= thread_num; ++i){
                loops[i] = std::make_shared<eventloop>(eventloop::init_state::start_async_svc);
            }
            tmp = new socket(ad_);   //按构造时指定的地址bind
            acc_ = std::make_unique<acceptor>(tmp);
            tmp = nullptr;   //socket所有权已转交acceptor，避免catch里二次释放
            //接入newconnection链：acceptor的reading_handle会调用本层handle
            acc_->set_newconnection([this](socket* s, channel* c){
                return newconnection_handle(s, c);
            });
            //closing/error从tcpserver下传到acceptor（必须设置）
            acc_->set_closing([this](){closing();});
            acc_->set_error([this](){error();});
            //监听socket必须非阻塞：reading_handle是while(true)收到EAGAIN为止
            if(acc_->enable_listen_socket_unblock() == -1)
                throw std::runtime_error("tcpserver::create_all_resource : 监听socket设置非阻塞失败");
        }
        catch(std::exception& ex){
            delete tmp;
            acc_.reset();
            loops.clear();
            fprintf(stderr, "tcpserver::create_all_resource : %s\n", ex.what());
            return false;
        }
        
        set_state(server_state::rescource_state);
        return true;
    }

    //仅在处于unknown_state或者init_state时有用
    //处于unknown_state补充对应缺少的资源
    //处于init_state时 调用create_all_resource()
    bool tcpserver::create_lacked_resource(){
        if(is_init_state()) return create_all_resource();
        else if(!is_unknown_state()) return true;

        //unknow_state处理逻辑
        socket* tmp = nullptr;
        try{
            if(loops.empty()){
                for(size_t i = 0; i <= thread_num; ++i){
                    loops[i] = std::make_shared<eventloop>(eventloop::init_state::start_async_svc);
                }
            }
            if(!acc_){
                tmp = new socket(ad_);
                acc_ = std::make_unique<acceptor>(tmp);
                tmp = nullptr;
            }
            if(!acc_->is_valid()){
                tmp = new socket(ad_);
                if(!acc_->legalize_socket(tmp)){
                    delete tmp;
                    return false;
                }
                tmp = nullptr;
            }
            acc_->set_newconnection([this](socket* s, channel* c){
                return newconnection_handle(s, c);
            });
            acc_->set_closing([this](){closing();});
            acc_->set_error([this](){error();});
            if(acc_->enable_listen_socket_unblock() == -1) return false;
            set_state(server_state::rescource_state);
            return true;
        }
        catch(std::exception& ex){
            delete tmp;
            return false;
        }
    }

    bool tcpserver::call_back_copy(call_back &func1, const call_back &func2){
         try{
            func1 = func2;
            return true;
        }
        catch(std::exception& ex){
            //错误输出
            fprintf(stderr, "tcpserver::call_back_copy : function赋值抛出异常\n");
            fprintf(stderr, ex.what());
            fprintf(stderr, "\n");
            return false;
        }
    }

    //启动：加入loop + 启动线程池跑loop + 最后listen，成功返回true（不阻塞）
    bool tcpserver::run(){
        if(is_running_state()) return true;
        if(is_init_state() && !create_all_resource()) return false;

        //监听channel加入主loop（未加入才加）
        channel* listen_ch = acc_->get_listen_channel();
        if(!listen_ch->get_loop() && listen_ch->add_to_eventloop(loops[0].get()) == -1){
            fprintf(stderr, "tcpserver::run : 监听channel加入eventloop失败\n");
            return false;
        }

        //启动线程池，并把每个loop作为任务投递
        if(!po_.start()){
            fprintf(stderr, "tcpserver::run : 线程池启动失败\n");
            return false;
        }
        for(auto& kv : loops){
            if(!po_.enqueue([loop = kv.second](){ loop->loop(); })){
                fprintf(stderr, "tcpserver::run : 投递loop任务失败\n");
                for(auto& kvv : loops) if(kvv.second) kvv.second->quit();
                po_.end();
                return false;
            }
        }

        //最后listen，方便失败回滚（重复listen返回EINVAL，视作已监听）
        if(acc_->listen(LISTEN_BACKLOG) == -1 && errno != EINVAL){
            fprintf(stderr, "tcpserver::run : listen失败\n");
            for(auto& kv : loops) if(kv.second) kv.second->quit();
            po_.end();
            return false;
        }

        set_state(server_state::running_state);
        return true;
    }

    //停止所有loop并等待线程退出（只能在running态、且只能在主线程调用）
    bool tcpserver::stop(){
        if(!is_running_state()) return false;
        for(auto& kv : loops) if(kv.second) kv.second->quit();
        po_.end();
        set_state(server_state::rescource_state);
        return true;
    }

    //清除所有资源，回到未初始化态（只能在资源态执行，即stop之后）
    bool tcpserver::cleanup(){
        if(!is_rescource_state()) return false;

        //清连接（先把表挪出来，锁外析构）
        std::map<int, std::shared_ptr<tcpconnection>> tmp;
        {
            std::lock_guard<std::mutex> lk(conn_mtx_);
            tmp.swap(cons_);
        }
        tmp.clear();   //~tcpconnection → ~channel → detach loop

        //关监听
        if(acc_) acc_.reset();

        //销毁所有eventloop
        loops.clear();

        set_state(server_state::init_state);
        return true;
    }

    bool tcpserver::is_init_state()const{
        return state.load(std::memory_order_acquire) == server_state::init_state;
    }

    bool tcpserver::is_rescource_state()const{
        return state.load(std::memory_order_acquire) == server_state::rescource_state;
    }

    bool tcpserver::is_running_state()const{
        return state.load(std::memory_order_acquire) == server_state::running_state;
    }

    bool tcpserver::is_unknown_state() const{
        return state.load(std::memory_order_acquire) == server_state::unknown_state;
    }

    //相对较慢，要判断当前是哪个阶段
    //建议用set_state(server_state sta)
    //unknown_state的下一个状态还是unknown_state，因为unknowstate是异常状态
    void tcpserver::next_state(){
        if(is_init_state())  set_state(server_state::rescource_state);
        else if(is_rescource_state()) set_state(server_state::running_state);
        else set_state(server_state::init_state);
    }

    void tcpserver::set_state(server_state sta){
        state.store(sta, std::memory_order_release);
    }

    //本层handle：新连接默认接线（tcpconnection接管sock/ch所有权）
    bool tcpserver::newconnection_handle(socket* sock, channel* ch){
        std::shared_ptr<tcpconnection> con;
        try{
            con = std::make_shared<tcpconnection>(sock, ch);
        }
        catch(std::exception& ex){
            //未接管所有权，由acceptor删除sock/ch
            fprintf(stderr, "tcpserver::newconnection_handle : 创建tcpconnection失败\n");
            return false;
        }

        //连接socket必须非阻塞，否则recv_all/send_all会阻塞loop
        if(con->enable_socket_unblock() == -1)
            fprintf(stderr, "tcpserver::newconnection_handle : 设置非阻塞失败\n");

        //下传上层回调：closing/error必须设置；pack_handling为数据通路
        con->set_closing([this, fd = sock->get_fd()](){closing_handle(fd);});
        con->set_error([this, fd = sock->get_fd()](){error_handle(fd);});
        con->set_pack_handling(pack_handling);
        con->set_pack_handle_error(pack_handle_error);

        try{
            std::lock_guard<std::mutex> lk(conn_mtx_);
            cons_.emplace(sock->get_fd(), con);
        }
        catch(std::exception& ex){
            //emplace失败时map未变（强异常保证）；所有权已转给tcpconnection，
            //这里不能返回false（否则acceptor会二次释放），让con析构自动释放sock/ch
            fprintf(stderr, "tcpserver::newconnection_handle : cons_插入失败\n");
            fprintf(stderr, "%s\n", ex.what());
            return true;
        }
        //选一个服务连接的子loop：0号是acceptor专用，连接分到1..thread_num轮询
        //thread_num==0时没有子loop，只能放0号
        size_t idx = 0;
        if(thread_num > 0){
            idx = 1 + (next_loop_.fetch_add(1, std::memory_order_relaxed) % thread_num);
        }
        eventloop* target = loops[(int)idx].get();
        //投递到目标loop的待加入队列并唤醒（由目标loop线程统一加入epoll）
        if(!target->add_pending_connection(con)){
            fprintf(stderr, "tcpserver::newconnection_handle : 连接投递到eventloop失败\n");
            //投递失败：从表里摘掉，函数末尾con析构（acceptor仍认为成功，避免二次释放）
            std::lock_guard<std::mutex> lk(conn_mtx_);
            cons_.erase(sock->get_fd());
        }
        return true;
    }

    //连接关闭：清理cons_后调用上层closing（必须设置，不判空）
    void tcpserver::closing_handle(int fd){
        std::shared_ptr<tcpconnection> tmp;
        {
            std::lock_guard<std::mutex> lk(conn_mtx_);
            auto it = cons_.find(fd);
            if(it != cons_.end()){
                tmp = it->second;
                cons_.erase(it);
            }
        }
        //锁外回调；tmp在函数尾析构
        closing();
    }

    //连接出错：清理cons_后调用上层error（必须设置，不判空）
    void tcpserver::error_handle(int fd){
        std::shared_ptr<tcpconnection> tmp;
        {
            std::lock_guard<std::mutex> lk(conn_mtx_);
            auto it = cons_.find(fd);
            if(it != cons_.end()){
                tmp = it->second;
                cons_.erase(it);
            }
        }
        //锁外回调
        error();
    }

    bool tcpserver::set_pack_handle(const pack_protocol &op){
        pack_protocol tmp = std::move(pack_handling);
        try{
            pack_handling = op;
            return true;
        }
        catch(std::exception& ex){
            //补上错误输出
            pack_handling = std::move(tmp);
            return false;
        }
    }

    bool tcpserver::set_pack_handle_error(const call_back &op){
        call_back tmp = std::move(pack_handle_error);
        if(!call_back_copy(pack_handle_error, op)){
            pack_handle_error = std::move(tmp);
            return false;
        }
        
        return true; 
    }

    bool tcpserver::set_closing(const call_back& op){
        return call_back_copy(closing, op);
    }

    bool tcpserver::set_error(const call_back& op){
        return call_back_copy(error, op);
    }

}
