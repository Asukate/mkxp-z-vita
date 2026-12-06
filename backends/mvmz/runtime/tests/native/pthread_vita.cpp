#include <cstdio>
#include <mutex>
#include <pthread.h>
static std::mutex mutex;
static bool workerAcquired;

static void *worker(void *) {
    workerAcquired = mutex.try_lock();
    if (workerAcquired) mutex.unlock();
    return nullptr;
}

int main() {
    FILE *result = fopen("ux0:/data/pthread-contract.txt", "w");
    if (!result) return 2;
    fprintf(result, "pthread contract start active=%d\n", __gthread_active_p());
    fflush(result);
    mutex.lock();
    pthread_t thread;
    const int rc = pthread_create(&thread, nullptr, worker, nullptr);
    if (rc) {
        fprintf(result, "FAIL create=%d\n", rc);
        fclose(result);
        return 3;
    }
    const int joined = pthread_join(thread, nullptr);
    mutex.unlock();
    const bool pass = joined == 0 && __gthread_active_p() && !workerAcquired;
    fprintf(result, "%s active=%d worker_acquired_owned_mutex=%d join=%d\n",
            pass ? "PASS" : "FAIL", __gthread_active_p(), workerAcquired, joined);
    fclose(result);
    return pass ? 0 : 1;
}
