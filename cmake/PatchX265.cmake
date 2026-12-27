# Repairs an x265 source tree before it is built (CMakeLists.txt's, for spatial video, and scripts/build-ffmpeg.sh's,
# for FFmpeg):
#
#   cmake -DX265_SOURCE=<tree>/source -P cmake/PatchX265.cmake
#
# x265 (3.5 to 4.2 at least) can hang for ever as an encode ends or is given up. A frame's thread that has finished
# waits its turn in RateControl::rateControlEnd: it looks whether the last frame has been given out (m_finalFrameCount)
# or the encoder is closing (m_bTerminated), and if not waits for the count of frames begun and ended to change.
# RateControl::setFinalFrameCount and RateControl::terminate set those and wake the waiters once, without changing the
# count, so a thread between its look and its wait sleeps through the only wake it will get, and x265_encoder_encode or
# x265_encoder_close never returns. Here the look is made again under the lock the wake takes.
#
# A tree already repaired is left as it is; one the repair does not fit stops the build. (threading.h, by which a
# repaired tree is known, is changed last.)
cmake_minimum_required(VERSION 3.16)
if(NOT EXISTS "${X265_SOURCE}/encoder/ratecontrol.cpp")
  message(FATAL_ERROR "X265_SOURCE (${X265_SOURCE}) is not x265's source folder")
endif()

# Replaces `from` by `to`, `times` times, in a file of the tree. (Read and written byte for byte: file(READ) into a
# quoted variable keeps semicolons and brackets.)
function(repair file from to times)
  file(READ "${X265_SOURCE}/${file}" text)
  string(REPLACE "\r\n" "\n" text "${text}")
  string(LENGTH "${text}" before)
  string(REPLACE "${from}" "" without "${text}")
  string(LENGTH "${without}" after)
  string(LENGTH "${from}" one)
  math(EXPR found "(${before} - ${after}) / ${one}")
  if(NOT found EQUAL times)
    message(FATAL_ERROR "x265's ${file} is not as this repair knows it (${found} of ${times} places found)")
  endif()
  string(REPLACE "${from}" "${to}" text "${text}")
  file(WRITE "${X265_SOURCE}/${file}" "${text}")
endfunction()

file(READ "${X265_SOURCE}/common/threading.h" threading)
string(FIND "${threading}" "waitForChangeOrEnd" done)
if(NOT done EQUAL -1)
  message(STATUS "x265 is repaired already")
  return()
endif()

repair(encoder/ratecontrol.cpp
"        if (m_finalFrameCount && orderValue >= 2 * m_finalFrameCount)
            break;
        orderValue = m_startEndOrder.waitForChange(orderValue);
"
"        if (m_finalFrameCount && orderValue >= 2 * m_finalFrameCount)
            break;
        orderValue = m_startEndOrder.waitForChangeOrEnd(orderValue, m_finalFrameCount, m_bTerminated);
" 1)

# (Windows' class, then POSIX threads'. The two are read under the lock, which their writers take, once they are set,
# to wake.)
repair(common/threading.h
"        if (m_val == prev)
            SleepConditionVariableCS(&m_cv, &m_cs, INFINITE);
        LeaveCriticalSection(&m_cs);
        return m_val;
    }
"
"        if (m_val == prev)
            SleepConditionVariableCS(&m_cv, &m_cs, INFINITE);
        LeaveCriticalSection(&m_cs);
        return m_val;
    }

    /* as waitForChange, but does not wait once 'closing' is set, or 'end' is and the value has reached twice it */
    int waitForChangeOrEnd(int prev, const volatile int& end, const volatile bool& closing)
    {
        EnterCriticalSection(&m_cs);
        if (m_val == prev && !closing && !(end && m_val >= 2 * end))
            SleepConditionVariableCS(&m_cv, &m_cs, INFINITE);
        int ret = m_val;
        LeaveCriticalSection(&m_cs);
        return ret;
    }
" 1)
repair(common/threading.h
"        if (m_val == prev)
            pthread_cond_wait(&m_cond, &m_mutex);
        pthread_mutex_unlock(&m_mutex);
        return m_val;
    }
"
"        if (m_val == prev)
            pthread_cond_wait(&m_cond, &m_mutex);
        pthread_mutex_unlock(&m_mutex);
        return m_val;
    }

    /* as waitForChange, but does not wait once 'closing' is set, or 'end' is and the value has reached twice it */
    int waitForChangeOrEnd(int prev, const volatile int& end, const volatile bool& closing)
    {
        pthread_mutex_lock(&m_mutex);
        if (m_val == prev && !closing && !(end && m_val >= 2 * end))
            pthread_cond_wait(&m_cond, &m_mutex);
        int ret = m_val;
        pthread_mutex_unlock(&m_mutex);
        return ret;
    }
" 1)
message(STATUS "x265 repaired: an encode's end, or its being closed, cannot be slept through")
