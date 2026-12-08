#pragma once
#include<deque>
#include<mutex>
#include<vector>
#include<utility>
#include<exception>
#include<cstdio>
#include"container.hpp"

namespace con{

    //全局锁队列：所有操作由同一把mutex保护
    template<typename T>
    class global_lock_queue : public container<T>{
        private:
            mutable std::mutex mtx_;
            std::deque<T> que_;

        public:
            size_t size()const override{
                std::lock_guard<std::mutex> locker(mtx_);
                return que_.size();
            }

            bool empty()const override{
                std::lock_guard<std::mutex> locker(mtx_);
                return que_.empty();
            }

            //右值入队
            bool push(T&& val) override{
                try{
                    std::lock_guard<std::mutex> locker(mtx_);
                    que_.emplace_back(std::move(val));
                }
                catch(std::exception& ex){
                    //输出错误信息
                    fprintf(stderr, "global_lock_queue::push(T&&) : emplace_back抛出异常\n");
                    fprintf(stderr, "%s\n", ex.what());
                    return false;
                }
                return true;
            }

            //左值入队
            bool push(const T& val) override{
                try{
                    std::lock_guard<std::mutex> locker(mtx_);
                    que_.emplace_back(val);
                }
                catch(std::exception& ex){
                    //输出错误信息
                    fprintf(stderr, "global_lock_queue::push(const T&) : emplace_back抛出异常\n");
                    fprintf(stderr, "%s\n", ex.what());
                    return false;
                }
                return true;
            }

            //弹出队首
            bool pop(T& val) override{
                try{
                    std::lock_guard<std::mutex> locker(mtx_);
                    if(que_.empty()) return false;
                    val = std::move(que_.front());
                    que_.pop_front();
                }
                catch(std::exception& ex){
                    //输出错误信息
                    fprintf(stderr, "global_lock_queue::pop : 赋值或pop_front抛出异常\n");
                    fprintf(stderr, "%s\n", ex.what());
                    return false;
                }
                return true;
            }

            //获取全部成员（拷贝到rec，不清空队列）
            //失败只会是内存分配失败，此时rec内容可能不完整
            bool get_all(std::vector<T>& rec)const{
                std::lock_guard<std::mutex> locker(mtx_);
                try{
                    rec.clear();
                    rec.reserve(que_.size());
                    rec.assign(que_.begin(), que_.end());
                }
                catch(std::exception& ex){
                    //输出错误信息
                    fprintf(stderr, "global_lock_queue::get_all : reserve或assign抛出异常\n");
                    fprintf(stderr, "%s\n", ex.what());
                    return false;
                }
                return true;
            }

            //转移全部成员（整体交换：不搬移元素、不扩容、不抛异常）
            //上锁后rec先清空，再与内部队列swap：que_变空，rec拿到全部成员
            void take_all(std::deque<T>& rec){
                std::lock_guard<std::mutex> locker(mtx_);
                rec.clear();
                rec.swap(que_);
            }
    };

}
