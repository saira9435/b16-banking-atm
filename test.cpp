#include <iostream>
#include <pthread.h>
#include <semaphore.h>
#include <vector>

void* hello(void*) {
    std::cout << "thread ok\n";
    return nullptr;
}

int main() {
    pthread_t t;
    pthread_create(&t, nullptr, hello, nullptr);
    pthread_join(t, nullptr);

    sem_t s;
    sem_init(&s, 0, 1);
    sem_wait(&s);
    sem_post(&s);
    sem_destroy(&s);

    std::vector<int> v = {1, 2, 3};
    std::cout << "g++ + pthread + semaphore ok, vector size " << v.size() << "\n";
    return 0;
}
