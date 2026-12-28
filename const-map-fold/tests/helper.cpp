// A separate file: legally modifies an element through const_cast.
void poke(const int &r) { const_cast<int &>(r) += 1000; }
