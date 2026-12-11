#pragma once
#include<sys/socket.h>
#include<fcntl.h>
#include<sys/epoll.h>
#include<netdb.h>
#include<errno.h>
#include<netinet/in.h>
#include<arpa/inet.h>
#include<iostream>
#include<vector>
#include<unistd.h>
#include<memory>
#include<functional>
#include<map>
#include<mutex>
#include"socket.h"
#include"channel.h"
#include"buffer.h"
#include"tcpconnection.h"
#include"acceptor.h"
#include"eventloop.h"
#include"tool/threadpool.h"

namespace ne{

    class tcpserver{
            using call_back = std::function<void()>;
            using pack_protocol = std::function<void(std::string&&, std::string&)>;
            static constexpr size_t DEFAULT_THREAD_SIZE = 16;
            static constexpr sa_family_t FA_ = AF_INET;
            static constexpr in_port_t DEFAULT_PORT_NUM = 8080;
            static constexpr int LISTEN_BACKLOG = 128;
        public:
            enum class server_state{init_state, unknown_state, rescource_state, running_state};

        private:
            std::atomic<server_state> state;
            size_t thread_num;
            std::atomic<size_t> next_loop_{0};   //子loop轮询下标
            const addr ad_;          //监听地址（ip+port+family+proto）
            std::unique_ptr<acceptor> acc_;
            std::mutex conn_mtx_;    //保护cons_
            std::map<int, std::shared_ptr<tcpconnection>> cons_;
            //0号是主loop（acceptor），1..thread_num是子loop
            std::map<int, std::shared_ptr<eventloop>> loops;
            tool::threadpool po_;
            //上层(main)传下来的function（必须设置，本层handle直接调用不判空）
            call_back closing;
            call_back error;

            //上层传递协议，处理pack,必须要有的function
            pack_protocol pack_handling;

            //可有可无function
            //不能抛异常
            call_back pack_handle_error;

        private:
            bool create_all_resource();

            bool create_lacked_resource();

            static bool call_back_copy(call_back& func1, const call_back& func2);

            //本层handle：新连接默认接线（创建tcpconnection、下传回调、加入cons_）
            bool newconnection_handle(socket* sock, channel* ch);

            //连接关闭/出错：清理cons_后调用上层closing/error
            void closing_handle(int fd);

            void error_handle(int fd);

        public:

            bool set_pack_handle(const pack_protocol& op);

            bool set_pack_handle_error(const call_back& op);

            bool set_closing(const call_back& op);

            bool set_error(const call_back& op);

            bool run();

            //停止loop（只能在running态调用）
            bool stop();

            //清除所有资源，回到未初始化态
            bool cleanup();

            bool is_init_state()const;

            bool is_rescource_state()const;

            bool is_running_state()const;

            bool is_unknown_state()const;

            void next_state();

            void set_state(server_state sta);

        public:
            tcpserver();

            tcpserver(size_t thread_num, bool running);

            //指定监听地址（ip+port+family+proto）
            tcpserver(const addr& ad, size_t thread_num, bool running);

            ~tcpserver();

            tcpserver(const tcpserver&) = delete;

            tcpserver& operator=(const tcpserver&) = delete;

            tcpserver(tcpserver&&) = delete;

            tcpserver& operator=(tcpserver&&) = delete;

    };
}
