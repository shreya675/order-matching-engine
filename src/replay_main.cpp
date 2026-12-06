// ome_replay: run a file of order commands through the book and print every
// event. With no argument it reads commands from standard input.
//
//   ome_replay tests/data/basic_scenario.txt
//
// The command and event formats are described in include/ome/replay.hpp.

#include <fstream>
#include <iostream>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: ome_replay [command-file]\n";
        return 2;
    }

    ome::OrderBook book;
    ome::ReplayStats stats;

    if (argc == 2) {
        std::ifstream file(argv[1]);
        if (!file) {
            std::cerr << "cannot open " << argv[1] << "\n";
            return 2;
        }
        stats = ome::replay(file, std::cout, book);
    } else {
        stats = ome::replay(std::cin, std::cout, book);
    }

    std::cerr << stats.commands << " commands, " << stats.events << " events, " << stats.bad_lines
              << " invalid lines, " << book.order_count() << " orders left in the book\n";
    return stats.bad_lines == 0 ? 0 : 1;
}
