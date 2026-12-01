#include <cassert>

#include "okaki/backend/seam.h"

int main() {
    assert(okaki::backend::cuda::backend_name() == "cuda");
    return 0;
}
