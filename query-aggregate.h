#pragma once

namespace raftdb_aggregate {

// Keep the arithmetic shared by the row, spill and columnar paths.
struct Acc {
    double sum = 0;
    double min = 0;
    double max = 0;
    int count = 0;
};

inline void acc_add(Acc& a, double value, int function) {
    if (a.count == 0 || value < a.min) a.min = value;
    if (a.count == 0 || value > a.max) a.max = value;
    if (function == 1 || function == 2) a.sum += value;
    ++a.count;
}

inline double acc_value(const Acc& a, int function) {
    switch (function) {
        case 0: return a.count;
        case 1: return a.sum;
        case 2: return a.count == 0 ? 0 : a.sum / a.count;
        case 3: return a.min;
        default: return a.max;
    }
}

}
