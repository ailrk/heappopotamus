/* what the files of toys/names.c share: an owner of something that only one of them knows */
struct hidden;
struct owner {
    struct hidden *what;
    int id;
};
extern struct owner *owners[8];
void others_make(void);
void others_say(void *file);
void hidden_make(void);
