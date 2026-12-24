#include <PrintBedViewPolicy.hpp>
#include <iostream>
#include <limits>

struct Matrix {
    double values[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double operator()(int row, int column) const { return values[row][column]; }
};

int main() {
    using GeoPlatform::Rendering::PrintBedViewPolicy;
    int failures = 0;
    auto check = [&](bool condition, const char* name) {
        if (!condition) { std::cerr << name << '\n'; ++failures; }
    };
    Matrix identity;
    PrintBedViewPolicy view;
    check(view.update({0, 0, -1}, identity) && !view.bottom(), "initial top");
    check(!view.update({1, 0, 0.005}, identity) && !view.bottom(), "top hysteresis");
    check(view.update({0, 0, 1}, identity) && view.bottom(), "bottom");
    check(view.gridOpacity() == 0.4f, "bottom grid");
    check(!view.update({1, 0, -0.005}, identity) && view.bottom(), "bottom hysteresis");
    check(view.update({0, 0, -1}, identity) && !view.bottom(), "restore top");
    check(view.gridOpacity() == 1.0f, "restore grid");
    check(!view.update({0, 0, 0}, identity) && !view.bottom(), "zero direction");
    check(!view.update({0, 0, std::numeric_limits<double>::quiet_NaN()}, identity), "invalid direction");
    Matrix rotated{{{1, 0, 0}, {0, 0, -3}, {0, 2, 0}}};
    check(view.update({0, -1, 0}, rotated) && view.bottom(), "rotated scaled bed");
    Matrix mirrored{{{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    check(view.update({0, 0, -1}, mirrored) && !view.bottom(), "mirrored bed");
    Matrix singular{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
    check(!view.update({0, 0, 1}, singular) && !view.bottom(), "singular transform");
    PrintBedViewPolicy otherView;
    otherView.update({0, 0, 1}, identity);
    check(otherView.bottom() && !view.bottom(), "view isolation");
    if (!failures) std::cout << "PrintBedViewPolicyCheck passed\n";
    return failures ? 1 : 0;
}
