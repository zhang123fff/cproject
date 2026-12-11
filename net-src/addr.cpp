#include"../net-include/addr.h"



namespace ne{

    const std::string& addr::get_ip()const noexcept{
        return ip_;
    }

    in_port_t addr::get_ports()const noexcept{
        return port_;
    }

    sa_family_t addr::get_fa_()const noexcept{
        return fa_;
    }
/*
    bool addr::get_sockaddrs_ipv4_tcp(std::vector<std::pair<socklen_t, sockaddr>>& addrs)const{
        addrinfo* hint;
        hint->ai_family = AF_INET;
        hint->ai_socktype = SOCK_STREAM;
        
        addrinfo* res = nullptr;
        
    }
   
    bool addr::get_sockaddr_ipv4_tcp(sockaddr& ad, socklen_t& len)const{

    }
*/

    int addr::get_po_()const noexcept{
        return po_;
    }

    //只获取string ip_的sockaddr
   
    //*ad需要用户自己释放
    //可以转换域名
    bool addr::get_sockaddr(sockaddr** ad, socklen_t* len)const noexcept{
        if(!ad || !len) return false;
        
        addrinfo* res = nullptr;
        
        //用snprintf构造端口串，避免std::to_string抛异常（本函数声明为noexcept）
        char port_str[8];
        snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port_));

        //过滤器
        addrinfo hint;
        memset(&hint, 0, sizeof(addrinfo));
        hint.ai_family = fa_;
        hint.ai_socktype = po_;

        if(getaddrinfo(ip_.c_str(), port_str, &hint, &res) == 0){
            sockaddr* tmp = (sockaddr*)malloc(res->ai_addrlen);
            if(tmp == nullptr) {
                freeaddrinfo(res);
                return false;
            }
            memcpy(tmp, res->ai_addr, res->ai_addrlen);
            *ad = tmp;
            *len = res->ai_addrlen;
            freeaddrinfo(res);
            return true;
        }
        else return false;
    }

    //设置默认值
    addr::addr(): fa_(AF_INET), po_(SOCK_STREAM), port_(0){

    }

    addr::addr(const std::string &ip, in_port_t port, sa_family_t fa, int po)
    {
        ip_ = ip;
        port_ = port;
        fa_ = fa;
        po_ = po;
    }

    addr::addr(const addr& others){
        //可能抛出异常
        ip_ = others.ip_;
        port_ = others.port_;
        fa_ = others.fa_;
        po_ = others.po_;
    }

    addr::addr(addr&& others)noexcept{
        ip_ = std::move(others.ip_);
        port_ = others.port_;
        fa_ = others.fa_;
        po_ = others.po_;
    }

    addr& addr::operator=(const addr& others){
        if (this == &others) return *this;
        //可能抛出异常
        ip_ = others.ip_;
        port_ = others.port_;
        fa_ = others.fa_;
        po_ = others.po_;
        return *this;
    }

    addr& addr::operator=(addr&& others)noexcept{
        if (this == &others) return *this;
        ip_ = std::move(others.ip_);
        port_ = others.port_;
        fa_ = others.fa_;
        po_ = others.po_;
        return *this;
    }

    addr::~addr(){

    }

    void addr::set_socktype(int socktype){
        po_ = socktype;
    }

    void addr::set_sa_family(sa_family_t fa){
        fa_ = fa;
    }

    bool addr::set_ip(const std::string& ip){
        try{
            ip_ = ip;
        }
        catch(std::exception& ex){
            //补上错误输出
            return false;
        }
        return true;
        
    }

    void addr::set_port_num(in_port_t port){
        port_ = port;
    }

    //失败时rec容量capacity可能变化（概率极小），其余情况都可以完全回滚
    bool addr::domain_to_ipv4_string(const std::string& dom, std::string& rec){
        //过滤器
        addrinfo hint{};
        hint.ai_family = AF_INET;
        hint.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if(getaddrinfo(dom.c_str(), nullptr, &hint, &res) != 0) return false;

        //获取第一个addrinfo的ip
        sockaddr_in* tmp = (sockaddr_in*)(res->ai_addr);
        char ipstr[IPV4_STRING_MAXLEN]{};

        //理论上不会失败，除非参数传错
        if(!inet_ntop(AF_INET, &tmp->sin_addr, ipstr, IPV4_STRING_MAXLEN)){
            freeaddrinfo(res);
            return false;
        }

        try{
            rec = ipstr;
        }
        catch(std::exception& ex){
            fprintf(stderr, "addr::domain_to_ipv4_string(const std::string& dom, std::string& rec) : string拷贝赋值抛出异常\n");
            fprintf(stderr, ex.what());
            fprintf(stderr, "\n");
            freeaddrinfo(res);
            return false;
        }
        freeaddrinfo(res);
        return true;
    }

    //一般不会出错，除非极端条件内存空间不足
    bool addr::write_all_info_into_addr(const std::string &ip, in_port_t port, sa_family_t fa, int po){
        try{
            ip_ = ip;
        }
        catch(std::exception& ex){
            fprintf(stderr, 
                "addr::write_all_info_into_addr(const std::string &ip, in_port_t port, sa_family_t fa, int po) : \n");
            fprintf(stderr, "string赋值抛出异常\n");
            fprintf(stderr, "%s\n", ex.what());
            return false;
        }
        port_ = port;
        fa_ = fa;
        po_ = po;
        return true;
    }

    bool addr::to_ipv4_string(std::string& rec)const{
        return domain_to_ipv4_string(ip_, rec);
    }






}