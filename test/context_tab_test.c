#include <stdio.h>
#include <string.h>
#include "context_tab.h"
#include "loader.h"
#include "loader_int.h"
struct prog *cur;
static struct prog a,b;
static int front=SLOT_GAME;
int loader_front(const char **id) {(void)id;return front;}
static int failures,checks;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);failures++;}}while(0)
static struct pin_context_tab tab,bad;
static struct pin_context_event event;
static void baseline(void){memset(&tab,0,sizeof tab);tab.size=sizeof tab;strcpy(tab.title,"MoonStream");tab.flags=PIN_CONTEXT_TAB_F_LIVE;tab.count=3;tab.rows[0].type=PIN_CONTEXT_INFO;strcpy(tab.rows[0].label,"Connected");tab.rows[1].type=PIN_CONTEXT_ACTION;tab.rows[1].id=7;strcpy(tab.rows[1].label,"Disconnect");tab.rows[2].type=PIN_CONTEXT_TOGGLE;tab.rows[2].id=9;strcpy(tab.rows[2].label,"Muted");event.size=sizeof event;}
#define REJECT(edit) do{bad=tab;edit;CHECK(context_tab_publish(&a,&bad)==PIN_E_INVAL);CHECK(context_tab_visible() && !strcmp(context_tab_visible()->title,"MoonStream"));}while(0)
int main(void){a.state=b.state=PROG_RUNNING;a.slot=b.slot=SLOT_GAME;cur=&a;baseline();
 CHECK(!context_tab_visible()&&!context_tab_live(&a));CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_live(&a));CHECK(context_tab_visible()!=&tab);
 strcpy(tab.rows[1].label,"App mutated");CHECK(!strcmp(context_tab_visible()->rows[1].label,"Disconnect"));baseline();
 REJECT(bad.size--);REJECT(bad.size++);REJECT(bad.flags=2);REJECT(bad.count=17);REJECT(bad.title[0]=0);REJECT(memset(bad.title,'x',sizeof bad.title));
 REJECT(bad.rows[0].label[0]=0);REJECT(memset(bad.rows[1].label,'x',64));REJECT(memset(bad.rows[1].value,'x',64));REJECT(bad.rows[0].type=0);REJECT(bad.rows[0].type=4);REJECT(bad.rows[0].flags=8);REJECT(bad.rows[0].id=2);REJECT(bad.rows[1].id=0);REJECT(bad.rows[2].id=7);REJECT(bad.rows[1].flags=PIN_CONTEXT_ROW_F_ON);
 CHECK(!context_tab_select(0)&&!context_tab_select(100));CHECK(context_tab_select(9));CHECK(!context_tab_select(7));
 tab.rows[2].flags=PIN_CONTEXT_ROW_F_ON;CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_take(&a,&event)==1&&event.id==9&&event.value==1);CHECK(context_tab_take(&a,&event)==0);CHECK(context_tab_select(9));CHECK(context_tab_take(&a,&event)==1&&event.value==0);
 tab.rows[1].flags=PIN_CONTEXT_ROW_F_DISABLED;CHECK(context_tab_publish(&a,&tab)==0);CHECK(!context_tab_select(7));tab.rows[1].flags=PIN_CONTEXT_ROW_F_DANGER;CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_select(7));CHECK(context_tab_take(&a,&event)==1&&event.id==7&&event.value==1);
 event.size--;CHECK(context_tab_take(&a,&event)==PIN_E_INVAL);event.size=sizeof event;CHECK(context_tab_take(&b,&event)==PIN_E_ACCES);CHECK(context_tab_clear(&b)==PIN_E_ACCES);context_tab_owner_gone(&b);CHECK(context_tab_visible()!=0);
 CHECK(context_tab_select(7));a.state=PROG_SUSPENDED;CHECK(!context_tab_visible()&&!context_tab_live(&a)&&!context_tab_select(9));CHECK(context_tab_take(&a,&event)==PIN_E_ACCES);CHECK(context_tab_clear(&a)==PIN_E_ACCES);CHECK(context_tab_publish(&a,&tab)==PIN_E_ACCES);a.state=PROG_RUNNING;CHECK(context_tab_take(&a,&event)==1);
 front=SLOT_SHELL;CHECK(!context_tab_visible()&&!context_tab_live(&a));front=SLOT_GAME;cur=&b;CHECK(!context_tab_visible()&&!context_tab_live(&a));CHECK(context_tab_publish(&a,&tab)==PIN_E_ACCES);
 CHECK(context_tab_publish(&b,&tab)==0);context_tab_owner_gone(&a);CHECK(context_tab_visible()!=0);CHECK(context_tab_live(&b));CHECK(context_tab_select(7));CHECK(context_tab_clear(&b)==0);CHECK(!context_tab_visible()&&context_tab_take(&b,&event)==PIN_E_ACCES);
 cur=&a;baseline();CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_select(7));tab.count=0;tab.flags=0;CHECK(context_tab_publish(&a,&tab)==0);CHECK(!context_tab_live(&a));CHECK(context_tab_take(&a,&event)==1&&event.id==7);CHECK(!context_tab_select(7));context_tab_owner_gone(&a);CHECK(!context_tab_visible());
 a.slot=SLOT_SHELL;CHECK(context_tab_publish(&a,&tab)==PIN_E_ACCES);a.slot=SLOT_GAME;a.state=PROG_EXITED;CHECK(context_tab_publish(&a,&tab)==PIN_E_ACCES);a.state=PROG_RUNNING;cur=0;CHECK(context_tab_publish(&a,&tab)==PIN_E_ACCES);CHECK(context_tab_publish(0,&tab)==PIN_E_ACCES);
 cur=&a;baseline();CHECK(context_tab_publish(&a,0)==PIN_E_INVAL);CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_take(&a,0)==PIN_E_INVAL);
 CHECK(context_tab_select(7));cur=&b;CHECK(context_tab_publish(&b,&tab)==0);CHECK(context_tab_take(&b,&event)==0);CHECK(!context_tab_live(&a));context_tab_owner_gone(&b);
 cur=&a;baseline();tab.count=16;for(unsigned i=0;i<16;i++){tab.rows[i].type=PIN_CONTEXT_ACTION;tab.rows[i].id=i+1;strcpy(tab.rows[i].label,"Action");}tab.rows[15].id=UINT32_MAX;CHECK(context_tab_publish(&a,&tab)==0);CHECK(context_tab_select(UINT32_MAX));CHECK(context_tab_take(&a,&event)==1&&event.id==UINT32_MAX&&event.value==1);
 for(int st=PROG_FREE;st<=PROG_PARKED;st++){if(st==PROG_RUNNING)continue;a.state=st;CHECK(!context_tab_visible()&&!context_tab_live(&a)&&!context_tab_select(1));}a.state=PROG_RUNNING;
 baseline();tab.rows[1].type=PIN_CONTEXT_CHOICE;tab.rows[1].flags=PIN_CONTEXT_CHOICE_INDEX(1);strcpy(tab.rows[1].value,"Auto|Low|High");CHECK(context_tab_publish(&a,&tab)==0);CHECK(!context_tab_select(7));CHECK(!context_tab_select_choice(7,3));CHECK(context_tab_select_choice(7,2));CHECK(context_tab_take(&a,&event)==1&&event.id==7&&event.value==2);
 REJECT(strcpy(bad.rows[1].value,"Auto||High"));REJECT(bad.rows[1].flags=PIN_CONTEXT_CHOICE_INDEX(7));REJECT(strcpy(bad.rows[1].value,"One"));
 context_tab_owner_gone(&a);CHECK(!context_tab_visible());
 printf("Context model: %d checks, %d failures\n",checks,failures);return !!failures;}
