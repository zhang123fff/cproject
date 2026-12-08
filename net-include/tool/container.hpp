#pragma once

#include <cstddef>
#include <vector>
#include <queue>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <optional>
#include <utility>
#include <stdexcept>
#include <limits>
#include<atomic>
#include<map>

namespace con{

    template<typename T>
    class container{
        public:
            virtual size_t size()const = 0;

            virtual bool empty()const = 0;

            virtual bool push(T&&) = 0;

            virtual bool pop(T&) = 0;

            virtual bool push(const T&) = 0;

        public:
            virtual ~container() = default;

    };

}