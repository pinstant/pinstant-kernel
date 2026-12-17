"""Build local copies with A33 platform changes. Leave upstream trees intact."""
from image import root,out,sys
b=out/sys.argv[1]
ui=(root/'dashboard/src/ui/ui.c').read_text()
ui=ui.replace("uploads_left = 2;","uploads_left = 5;")
(b/'ui.c').write_text(ui)
game=root/'sdk/games/snake'
src=game/'src'
main=(src/'main.c').read_text().replace("Arrows / WASD","D-pad").replace("Enter","A").replace("Esc","Start")
if sys.argv[1] == "uefi":
    main=(src/'main.c').read_text()
(b/'snake.c').write_text(main)
gfx=(src/'gfx_pgl.c').read_text().replace('pgl_init(SCREEN_W, SCREEN_H)','pgl_init(640, 480)').replace('glViewport(0, 0, SCREEN_W, SCREEN_H)','glViewport(0, 60, 640, 360)')
if sys.argv[1] == "uefi":
    gfx=(src/'gfx_pgl.c').read_text()
(b/'snake_pgl.c').write_text(gfx)
events=(root/'sdk/runtime/libpin/input.c').read_text()
(b/'events.c').write_text(events+'''
void input_reset(void){
    quit=local_quit=paused=suspending=save_edge=0;
    memset(pad_held,0,sizeof pad_held);
    memset(pad_on,0,sizeof pad_on);
    pin_input_event_hook=NULL;
}
''')
with (b/'snake_media.h').open('w') as f:
    for i,kind in enumerate(('icon','hero','logo','card','cover')):
        data=(game/'media'/(kind+'.png')).read_bytes()
        f.write('static const unsigned char png%d[]={'%i+','.join(map(str,data))+'};\n')
