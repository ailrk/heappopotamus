struct hidden {
    int secret;
    struct hidden *more[2];
};
struct hidden one = { 42, { &one, 0 } }, *far = &one;
