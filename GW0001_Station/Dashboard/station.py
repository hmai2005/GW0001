"""GW001 Station - native desktop UI. No browser or HTTP service."""
import os,sys,threading,time,sqlite3,csv,shutil,queue,copy,traceback
from pathlib import Path
from urllib.parse import urlencode
import tkinter as tk
from tkinter import ttk,messagebox,filedialog,simpledialog
import monitor as m
import local_sql

LIGHT=['#edf2f6','#ffffff','#12283b','#53697d','#d5dfe7','#007769','#e0f6ee','#b63839','#fce9e6','#f5f8fb','#165bae']
DARK=['#09121e','#132235','#eef5ff','#a7bbcf','#293c52','#57e3c4','#123f41','#ff958a','#492634','#192d43','#7cbaff']
NAV='#0c1c30'
MINT='#49e3c3'
FONT='Segoe UI' if os.name=='nt' else 'DejaVu Sans'
MONO='Consolas' if os.name=='nt' else 'DejaVu Sans Mono'
def size(n):
    if n is None or n<0:return '—'
    for unit in ('B','KiB','MiB','GiB'):
        if n<1024 or unit=='GiB':return f'{n:.1f} {unit}'
        n/=1024
def volt(x):return '—' if x is None else f'{x/1000:.3f}'
def dt(t):return time.strftime('%H:%M:%S',time.localtime(t)) if t else '—'
def timestamp():return time.strftime('%Y%m%d_%H%M%S')
def notice(e):messagebox.showerror('GW001 Station',str(e))
def listen(store):
    # Independent listeners. Unplugging Ethernet must not stop the Wi-Fi port.
    servers={}
    while True:
        errors=[]
        for host in (m.HOST,m.WIFI_HOST):
            if host in servers:continue
            try:srv=m.DirectTCP((host,5000),m.Handler)
            except OSError as exc:
                errors.append(f'{host}: {getattr(exc,"winerror",None) or exc.errno}')
                continue
            srv.store=store;servers[host]=srv
            threading.Thread(target=srv.serve_forever,daemon=True).start()
        with m.LOCK:
            m.state.update(listener='ready' if servers else 'busy',
                           bind_error='TCP 5000 · '+', '.join(errors),
                           eth=m.HOST in servers,wifi=m.WIFI_HOST in servers)
        time.sleep(3)

class Station:
    def __init__(self,root):
        self.root=root
        root.title('GW001 Station R6   •   Ethernet / Wi-Fi   •   SQLite')
        root.geometry('1320x810');root.minsize(1020,670)
        root.protocol('WM_DELETE_WINDOW',self.exit)
        root.report_callback_exception=lambda kind,e,tb:notice(e)
        self.dark=True;self.page=0;self.busy=False;self.ui=queue.Queue()
        self.lastkey=None;self.tab=0;self.s={};self.serial=0
        self.build()
        self.tick()
    def exit(self):
        with m.LOCK:active=m.state['ota'].get('phase') in m.busy
        if active and not messagebox.askyesno('OTA','Đang cập nhật firmware. Thoát có thể làm gián đoạn nạp. Vẫn thoát?'):return
        self.root.destroy()
    def run(self,fn,done):
        def worker():
            try:result=fn()
            except Exception as e:self.ui.put((notice,e))
            else:self.ui.put((done,result))
        threading.Thread(target=worker,daemon=True).start()
    def frame(self,parent,bg=None,**kw):return tk.Frame(parent,bg=bg or parent['bg'],**kw)
    def label(self,p,text='',sz=13,c=None,b=False,mono=False,**kw):
        return tk.Label(p,text=text,bg=p['bg'],fg=c or self.fg,font=(MONO if mono else FONT,-sz,'bold' if b else 'normal'),anchor='w',bd=0,padx=0,pady=0,**kw)
    def btn(self,p,text,fn,primary=False):
        return tk.Button(p,text=text,command=fn,font=(FONT,-13,'bold'),bg='#08776c' if primary else self.sub,fg='white' if primary else self.fg,activebackground='#0f9285',activeforeground='white',disabledforeground=self.muted,relief='flat',cursor='hand2',padx=13,pady=7,bd=0,highlightthickness=0)
    def row(self,p,pad=0):
        f=self.frame(p);f.pack(fill='x',pady=pad);return f
    def card(self,p):
        return self.frame(p,self.panel,highlightthickness=1,highlightbackground=self.line,padx=17,pady=14)
    def theme(self):
        self.dark=not self.dark;self.build()
    def build(self):
        for w in self.root.winfo_children():w.destroy()
        self.bg,self.panel,self.fg,self.muted,self.line,self.teal,self.soft,self.red,self.alert,self.sub,self.blue=DARK if self.dark else LIGHT
        self.root.configure(bg=self.bg)
        style=ttk.Style();style.theme_use('clam')
        style.configure('TEntry',fieldbackground=self.sub,foreground=self.fg,insertcolor=self.teal,bordercolor=self.line,lightcolor=self.line,darkcolor=self.line)
        style.configure('TCombobox',arrowcolor=self.teal,bordercolor=self.line,lightcolor=self.line,darkcolor=self.line,background=self.panel)
        style.map('TCombobox',fieldbackground=[('readonly',self.sub)],foreground=[('readonly',self.fg)],selectbackground=[('readonly',self.sub)],selectforeground=[('readonly',self.fg)])
        style.configure('Treeview',bordercolor=self.line,lightcolor=self.line,darkcolor=self.line,background=self.panel,fieldbackground=self.panel,foreground=self.fg,rowheight=32,font=(FONT,-13),borderwidth=0)
        style.configure('Treeview.Heading',background=self.sub,foreground=self.muted,font=(FONT,-12,'bold'),relief='flat')
        style.map('Treeview',background=[('selected','#166760')],foreground=[('selected','white')])
        style.configure('TProgressbar',troughcolor=self.line,background=self.teal,thickness=8)
        header=self.frame(self.root,NAV,height=64);header.pack(fill='x');header.pack_propagate(False)
        logo=tk.Canvas(header,bg=NAV,width=42,height=42,highlightthickness=0);logo.pack(side='left',padx=(20,10))
        for x,y in [(6,6),(27,6),(6,27),(27,27)]:logo.create_rectangle(x,y,x+10,y+10,outline=MINT,width=2,fill=MINT if x==27 and y==6 else NAV)
        self.label(header,'GW001',21,'white',True).pack(side='left')
        self.label(header,' STATION',14,MINT,True).pack(side='left',padx=(0,44))
        self.nav=[]
        for i,title in enumerate(('Tổng quan','Thẻ SD','Database')):
            btn=self.btn(header,title,lambda i=i:self.show(i));btn.pack(side='left',fill='y',padx=2)
            self.nav.append(btn)
        self.btn(header,'Sáng' if self.dark else 'Tối',self.theme).pack(side='right',padx=22)
        self.clock=self.label(header,'',15,'#edf5fc',True,True);self.clock.pack(side='right')
        foot=self.frame(self.root,NAV);foot.pack(side='bottom',fill='x')
        self.status=self.label(foot,'',12,'#c3d5e7');self.status.pack(side='left',padx=22,pady=8)
        self.dbfoot=self.label(foot,'',12,'#aac3d8',False,True);self.dbfoot.pack(side='right',padx=22)
        self.body=self.frame(self.root,padx=24,pady=16);self.body.pack(fill='both',expand=True)
        self.show(self.page)
    def show(self,i):
        self.page=i;self.serial+=1
        for w in self.body.winfo_children():w.destroy()
        for j,b in enumerate(self.nav):b.configure(bg='#193752' if j==i else NAV,fg=MINT if j==i else '#c1cfdd',padx=22)
        top=self.row(self.body);self.label(top,['Giám sát trực tiếp','Thẻ nhớ gateway','Quản lý dữ liệu'][i],23,b=True).pack(side='left',pady=5)
        self.badge=self.label(top,'',13,self.teal,True);self.badge.pack(side='left',padx=18)
        self.main=self.frame(self.body);self.main.pack(fill='both',expand=True,pady=(12,0))
        (self.overview,self.sd,self.database)[i](top)
        self.update()
    def overview(self,top):
        self.btn(top,'＋  Thêm node',lambda:self.editor(),True).pack(side='right')
        self.ota=self.btn(top,'Nạp firmware (Wi-Fi)',self.flash);self.ota.pack(side='right',padx=8)
        self.wifi=self.btn(top,'Bật Wi-Fi',lambda:self.control('/radio/OFF' if self.s.get('radio') else '/radio/ON'));self.wifi.pack(side='right')
        right=self.frame(self.main,width=310);right.pack(side='right',fill='y',padx=(16,0));right.pack_propagate(False)
        self.info={}
        for title,fields in [('GATEWAY',('Đường truyền','IP bo','Firmware','Wi-Fi')),('NGUỒN CHÍNH',('Trạng thái','+5VD ước tính','ADC • GPIO7')),('THẺ SD',('Thẻ nhớ','SEQ / ACK','Chờ gửi'))]:
            card=self.card(right);card.pack(fill='x',pady=(0,12))
            self.label(card,title,12,self.teal,True).pack(anchor='w',pady=(0,7))
            for field in fields:
                r=self.row(card,4);self.label(r,field,13,self.muted).pack(side='left')
                self.info[field]=self.label(r,'—',14,b=True,mono=True);self.info[field].pack(side='right')
        self.tip=self.label(right,'',13,self.muted,wraplength=295,justify='left');self.tip.pack(anchor='w')
        left=self.frame(self.main);left.pack(fill='both',expand=True)
        self.label(left,'ANALOG INPUT    /    V',12,self.muted,True).pack(anchor='w',pady=(0,9))
        ais=self.row(left);self.ais=[]
        for i in range(2):
            ais.columnconfigure(i,weight=1,uniform='ai')
            card=self.card(ais);card.grid(row=0,column=i,sticky='nsew',padx=(0,6) if not i else (6,0))
            self.label(card,f'AIN{i}   •   GPIO{2-i}',14,self.blue,True).pack(anchor='w')
            val=self.label(card,'— V',32,b=True,mono=True);val.pack(anchor='w',pady=4)
            raw=self.label(card,'',13,self.muted);raw.pack(anchor='w')
            self.ais.append((val,raw))
        self.count=self.label(left,'RS485',12,self.muted,True);self.count.pack(anchor='w',pady=(20,10))
        self.grid=self.frame(left);self.grid.pack(fill='x')
        self.grid.columnconfigure((0,1),weight=1,uniform='nodes')
        self.pages=self.row(left)
        self.index=0;self.lastkey=None
        box=self.frame(left,self.panel,highlightthickness=1,highlightbackground=self.line)
        box.pack(fill='both',expand=True,pady=(4,0))
        head=self.row(box,4)
        self.label(head,'Lịch sử LIVE',15,b=True).pack(side='left',padx=12)
        self.history_count=self.label(head,'',12,self.muted);self.history_count.pack(side='left')
        self.frozen=None
        self.freeze=self.btn(head,'Tạm dừng',self.pause_history)
        self.freeze.configure(pady=4,padx=9);self.freeze.pack(side='right',padx=6)
        self.node_filter=ttk.Combobox(head,state='readonly',width=12,values=['Tất cả node'])
        self.node_filter.current(0);self.node_filter.pack(side='right',padx=5)
        fields=['Giờ nhận','Node','SEQ','Nhiệt độ °C','Độ ẩm %RH','RTC']
        self.history=ttk.Treeview(box,columns=fields,show='headings',height=1)
        for k,width in zip(fields,[85,64,76,92,90,172]):
            self.history.heading(k,text=k)
            self.history.column(k,width=width,minwidth=40,anchor='center')
        scroll=ttk.Scrollbar(box,command=self.history.yview)
        scroll.pack(side='right',fill='y');self.history.configure(yscrollcommand=scroll.set)
        self.history.pack(fill='both',expand=True)
        self.history.tag_configure('alt',background=self.sub)
        self.hist_key=None
    def pause_history(self):
        with m.LOCK:self.frozen=tuple(m.live_history) if self.frozen is None else None
        self.freeze['text']='Tiếp tục' if self.frozen is not None else 'Tạm dừng'
        self.update()
    def refresh_history(self,nodes):
        with m.LOCK:rows=tuple(m.live_history) if self.frozen is None else self.frozen
        options=['Tất cả node']+[f'ID {i:02}' for i in sorted(set(nodes)|{r[1] for r in rows})]
        choice=self.node_filter.get()
        if tuple(options)!=tuple(self.node_filter['values']):self.node_filter['values']=options
        if choice not in options:choice=options[0];self.node_filter.set(choice)
        key=(choice,rows,self.frozen is not None)
        if key==self.hist_key:return
        self.hist_key=key
        if choice!=options[0]:rows=[r for r in rows if r[1]==int(choice[3:])]
        self.history_count['text']=('Đã dừng hiển thị  •  ' if self.frozen is not None else '')+(f'{len(rows)} mẫu trong phiên' if rows else 'Chưa nhận mẫu RS485')
        self.history.delete(*self.history.get_children())
        for j,(ts,n,q,t,h,rtc) in enumerate(rows):
            self.history.insert('','end',values=(dt(ts),f'ID {n:02}',q,f'{t:.2f}',f'{h:.2f}',rtc[:19].replace('T',' ') if rtc!='NA' else '—'),tags=('alt',) if j%2 else ())
        self.history.yview_moveto(0)
    def step(self,n):
        self.index+=n;self.update()
    def make_nodes(self,nodes):
        per=4 if self.root.winfo_height()>=850 else 2
        pages=max(1,(len(nodes)+per-1)//per)
        self.index=max(0,min(self.index,pages-1))
        key=(tuple(nodes.items()),self.index,per)
        if key==self.lastkey:return
        self.lastkey=key;self.cards={}
        for p in [self.grid,self.pages]:
            for w in p.winfo_children():w.destroy()
        for i,(n,name) in enumerate(list(nodes.items())[self.index*per:self.index*per+per]):
            c=self.card(self.grid);c.grid(row=i//2,column=i%2,sticky='nsew',padx=(0,6) if i%2==0 else (6,0),pady=(0,10))
            r=self.row(c)
            edit=self.btn(r,'···',lambda n=n:self.editor(n));edit.configure(padx=7,pady=1);edit.pack(side='right')
            badge=self.label(r,'',12,self.teal,True);badge.pack(side='right',padx=9)
            self.label(r,name[:18],16,b=True).pack(side='left')
            r=self.row(c,9)
            temp=self.label(r,'',28,b=True,mono=True);temp.pack(side='left')
            rh=self.label(r,'',23,self.teal,True,True);rh.pack(side='right')
            meta=self.label(c,'',12,self.muted,mono=True);meta.pack(anchor='w')
            self.cards[n]=(badge,temp,rh,meta)
        if pages>1:
            for text,delta in [('‹ Trước',-1),('Sau ›',1)]:
                b=self.btn(self.pages,text,lambda k=delta:self.step(k));b.pack(side='left',padx=3)
                if not 0<=self.index+delta<pages:b['state']='disabled'
            self.label(self.pages,f'Trang {self.index+1} / {pages}',13,self.muted).pack(side='right')
    def editor(self,n=None):
        w=tk.Toplevel(self.root);w.title('Cấu hình RS485');w.configure(bg=self.panel,padx=24,pady=20);w.transient(self.root)
        w.grab_set();w.resizable(False,False)
        self.label(w,'Địa chỉ Modbus RTU  ·  1 – 247',14,b=True).pack(anchor='w')
        field=tk.Entry(w,font=(FONT,-16),width=32);field.pack(fill='x',pady=8,ipady=4)
        field.insert(0,str(n) if n else '');field.focus()
        self.label(w,'Tên hiển thị',14,b=True).pack(anchor='w')
        name=tk.Entry(w,font=(FONT,-16));name.pack(fill='x',pady=8,ipady=4)
        if n:field['state']='readonly';name.insert(0,m.state['panels'][n])
        self.label(w,'FC04  •  Thanh ghi 0–1  •  9600 8E1',13,self.muted).pack(anchor='w')
        def save(remove=False):
            try:
                i=int(field.get())
                if not 1<=i<=247 or (not n and i in m.state['panels']):raise ValueError('ID phải từ 1–247 và chưa được dùng.')
                if remove and not messagebox.askyesno('Ngừng hỏi node',f'Bỏ ID {i} khỏi danh sách? Lịch sử vẫn giữ.',parent=w):return
                m.edit_panel(i,None if remove else name.get())
                if not remove:self.index=sorted(m.state['panels']).index(i)//4
                w.destroy();self.update()
            except Exception as e:messagebox.showerror('Node RS485',str(e),parent=w)
        r=self.row(w,12);self.btn(r,'Lưu',save,True).pack(side='right')
        if n:self.btn(r,'Bỏ node',lambda:save(True)).pack(side='left')
        w.bind('<Return>',lambda e:save())
    def control(self,path):
        try:
            with m.LOCK:m.control(path)
        except Exception as e:notice(e)
        self.update()
    def flash(self):
        path=filedialog.askopenfilename(filetypes=[('GW001 application','*.bin')])
        if not path or not messagebox.askyesno('OTA Gateway','Nạp '+Path(path).name+'? Chỉ nạp qua Wi-Fi, không cần rút dây Ethernet. Bo tạm dừng đo. Giữ nguồn và Wi-Fi ổn định.'):return
        try:
            from image_format import MAX
            if os.path.getsize(path)>MAX:raise ValueError('File vượt vùng OTA của Gateway 8 MB.')
            image=Path(path).read_bytes()
            with m.LOCK:m.queue_image(image)
        except Exception as e:notice(e)
    def sd(self,top):
        self.btn(top,'Mở CSV / ACK trên máy',self.localfile).pack(side='right')
        self.btn(top,'Xuất CSV đồng bộ',lambda:self.export(True)).pack(side='right',padx=8)
        left=self.card(self.main);left.pack(side='left',fill='y',padx=(0,14))
        self.label(left,'THƯ MỤC GỐC   /   GW001',12,self.teal,True).pack(anchor='w',pady=(0,10))
        self.fileRows=[]
        for name in m.FILES:
            r=self.row(left,8);b=self.btn(r,'Đọc thẻ',lambda path=name:self.control('/read/'+path));b.pack(side='right',padx=(24,0))
            self.label(r,name,15,b=True).pack(anchor='w')
            sz=self.label(r,'',13,self.muted);sz.pack(anchor='w')
            self.fileRows.append((sz,b))
        self.sync=self.label(left,'',13,self.muted,justify='left',wraplength=260);self.sync.pack(anchor='w',pady=12)
        c=self.card(self.main);c.pack(fill='both',expand=True)
        r=self.row(c)
        self.save=self.btn(r,'Lưu bản sao',self.saveas,True);self.save.pack(side='right')
        self.stop=self.btn(r,'Hủy',lambda:self.control('/cancel'));self.stop.pack(side='right',padx=6)
        self.filename=self.label(r,'',16,b=True);self.filename.pack(side='left')
        self.progress=ttk.Progressbar(c,maximum=100);self.progress.pack(fill='x',pady=12)
        self.detail=self.label(c,'',13,self.teal);self.detail.pack(anchor='w',pady=(0,15))
        self.preview=tk.Text(c,relief='flat',wrap='none',bg=self.sub,fg=self.fg,font=(MONO,-14),padx=12,pady=10)
        self.preview.pack(fill='both',expand=True)
        self.peek=None;self.preview.configure(state='disabled')
    def preview_file(self,path):
        with open(path,'rb') as f:data=f.read(16384)
        self.preview.configure(state='normal');self.preview.delete('1.0','end')
        self.preview.insert('end','16 KiB đầu   /   '+Path(path).name+'\n\n'+data.decode('utf-8-sig','replace'))
        self.preview.configure(state='disabled')
    def localfile(self):
        path=filedialog.askopenfilename(filetypes=[('CSV và ACK','*.csv *.txt')])
        if path:self.preview_file(path)
    def saveas(self):
        name=m.state['job']['name']
        path=filedialog.asksaveasfilename(initialfile=name)
        if path:self.run(lambda:shutil.copyfile(m.HOME/name,path),lambda p:messagebox.showinfo('Thẻ SD','Đã lưu '+p))
    def database(self,top):
        self.btn(top,'Sao lưu SQLite',self.backup).pack(side='right',padx=4)
        self.btn(top,'Xuất CSV',self.export).pack(side='right',padx=4)
        self.btn(top,'Truy vấn SQL',self.console,True).pack(side='right',padx=4)
        grid=self.row(self.main);self.metrics_text=[]
        for i,caption in enumerate(('MẪU RS485','ANALOG + RTC','SỰ KIỆN NGUỒN','DUNG LƯỢNG SQLITE')):
            grid.columnconfigure(i,weight=1,uniform='stat')
            card=self.card(grid);card.configure(pady=9,padx=14)
            card.grid(row=0,column=i,sticky='ew',padx=(0,10 if i<3 else 0))
            self.label(card,caption,12,self.muted,True).pack(anchor='w')
            val=self.label(card,'—',22,[self.teal,self.blue,self.fg,self.fg][i],True,True)
            val.pack(anchor='w',pady=(4,0));self.metrics_text.append(val)
        line=self.row(self.main,8)
        for label,days in [('Tất cả ngày',0),('7 ngày',7),('Hôm nay',1)]:
            self.btn(line,label,lambda n=days:self.range_days(n)).pack(side='right',padx=3)
        self.label(line,'●  SQLite   /   Laptop     •     data/gateway.sqlite3',13,self.teal,True).pack(side='left')
        self.history_panel()
    def range_days(self,days):
        import datetime as dt
        today=dt.date.today()
        for e,val in zip(self.filter[:2],[today-dt.timedelta(days=max(0,days-1)),today]):
            e.delete(0,'end')
            if days:e.insert(0,val.isoformat())
        self.table(self.tab,False)
    def console(self):
        self.serial+=1
        for w in self.body.winfo_children():w.destroy()
        top=self.row(self.body)
        self.label(top,'Truy vấn SQLite',22,b=True).pack(side='left')
        self.label(top,'CHỈ ĐỌC   /   500 dòng',12,self.teal,True).pack(side='left',padx=16)
        self.badge=self.label(top,'',12,self.teal,True);self.badge.pack(side='left',padx=10)
        self.btn(top,'‹  Quay lại',lambda:self.show(2)).pack(side='right')
        box=self.card(self.body);box.pack(fill='both',expand=True,pady=(12,0))
        r=self.row(box)
        picker=ttk.Combobox(r,values=list(local_sql.REPORTS),state='readonly',width=32)
        picker.pack(side='left',ipady=4);picker.current(0)
        editor=tk.Text(box,height=5,font=(MONO,-14),bg=self.sub,fg=self.fg,insertbackground=self.teal,padx=10,pady=9,relief='flat',undo=True)
        editor.pack(fill='x',pady=9)
        msg=self.label(box,'',13,self.muted);msg.pack(anchor='w',pady=(0,8))
        view=self.frame(box);view.pack(fill='both',expand=True)
        tree=ttk.Treeview(view,show='headings',height=1)
        for orient,side,axis in [('horizontal','bottom','x'),('vertical','right','y')]:
            bar=ttk.Scrollbar(view,orient=orient,command=getattr(tree,axis+'view'))
            bar.pack(side=side,fill=axis);tree[axis+'scrollcommand']=bar.set
        tree.pack(fill='both',expand=True)
        result=[]
        def save():
            path=filedialog.asksaveasfilename(defaultextension='.csv',initialfile='SQL_'+timestamp()+'.csv')
            if path and Path(path).suffix.lower()=='.csv':
                with open(path,'w',encoding='utf-8-sig',newline='') as f:csv.writer(f).writerows(result)
        def execute(*args):
            query=editor.get('1.0','end').strip()
            self.serial+=1;ticket=self.serial
            msg.configure(text='Đang truy vấn…',fg=self.muted)
            result.clear();export['state']='disabled';go['state']='disabled'
            tree.delete(*tree.get_children())
            def task():
                try:return local_sql.run(m.HOME/'gateway.sqlite3',query)
                except Exception as e:return str(e)
            def done(data):
                if not tree.winfo_exists():return
                go['state']='normal'
                if ticket!=self.serial:return
                if isinstance(data,str):msg.configure(text=data[:100],fg=self.red);return
                names,rows,more=data
                tree['columns']=[str(i) for i in range(len(names))]
                for i,name in enumerate(names):
                    tree.heading(str(i),text=name);tree.column(str(i),anchor='center',width=185 if i==0 or name=='rtc' else 120)
                tree.tag_configure('alt',background=self.sub)
                for i,row in enumerate(rows):tree.insert('','end',values=['—' if x is None else x for x in row],tags=('alt',) if i%2 else ())
                result.extend([names,*rows]);export['state']='normal'
                msg.configure(text=f'{len(rows)} dòng'+(' đầu tiên  •  Dùng bộ lọc để xem thêm' if more else '   •   Ctrl + Enter để chạy lại'),fg=self.teal)
            self.run(task,done)
            return 'break'
        def select(*args):
            editor.delete('1.0','end');editor.insert('1.0',local_sql.REPORTS[picker.get()]);execute()
        go=self.btn(r,'Chạy SQL',execute,True);go.pack(side='right')
        export=self.btn(r,'Xuất kết quả CSV',save);export.pack(side='right',padx=6)
        picker.bind('<<ComboboxSelected>>',select);editor.bind('<Control-Return>',execute);select()
    def history_panel(self):
        c=self.card(self.main);c.pack(fill='both',expand=True)
        r=self.row(c);self.tabs=[]
        for i,name in enumerate(('RS485','AI + RTC trên SD','Nguồn & trạng thái','Cảnh báo')):
            b=self.btn(r,name,lambda n=i:self.table(n));b.pack(side='left',padx=(0,5));self.tabs.append(b)
        r=self.row(c,12)
        self.filter=[]
        for i,text in enumerate(('Từ ngày','Đến hết','Bộ lọc')):
            self.label(r,text,13,self.muted).pack(side='left',padx=(0,6))
            w=ttk.Combobox(r,width=17,state='readonly') if i==2 else ttk.Entry(r,width=13)
            w.pack(side='left',padx=(0,12),ipady=3);self.filter.append(w)
        self.btn(r,'Áp dụng',lambda:self.table(self.tab,False),True).pack(side='left')
        self.label(r,'YYYY-MM-DD',12,self.muted).pack(side='left',padx=10)
        tr=self.frame(c);tr.pack(fill='both',expand=True)
        self.tree=ttk.Treeview(tr,show='headings',height=1)
        for orient,side,axis in [('horizontal','bottom','x'),('vertical','right','y')]:
            scroll=ttk.Scrollbar(tr,orient=orient,command=getattr(self.tree,axis+'view'))
            scroll.pack(side=side,fill=axis);self.tree[axis+'scrollcommand']=scroll.set
        self.tree.pack(fill='both',expand=True)
        r=self.row(c,6)
        self.summary=self.label(r,'',13,self.muted);self.summary.pack(side='left')
        self.next=self.btn(r,'Cũ hơn  ›',lambda:self.move(1));self.next.pack(side='right')
        self.prev=self.btn(r,'‹  Mới hơn',lambda:self.move(-1));self.prev.pack(side='right',padx=8)
        self.table(self.tab)
    def move(self,way):
        if way>0 and self.cursor:self.trail.append(self.cursor)
        elif way<0 and len(self.trail)>1:self.trail.pop()
        self.load()
    def table(self,i,reset=True):
        self.tab=i
        for j,b in enumerate(self.tabs):b.configure(bg=self.soft if i==j else self.sub,fg=self.teal if i==j else self.fg)
        self.tbl=['samples','analog','status','events'][i]
        if reset:
            items=[list(map(str,range(1,248))),[],['ETH','WIFI'],['POWER_WARNING','POWER_RECOVERED']][i]
            self.filter[2]['values']=['Tất cả']+items;self.filter[2].current(0)
        self.filter[2]['state']='disabled' if i==1 else 'readonly'
        start,end,group=[w.get() for w in self.filter]
        if group=='Tất cả':group=''
        try:
            if start and end and start>end:raise ValueError()
            self.where,self.values=m.filters(self.tbl,'?'+urlencode(dict(start=start,end=end,group=group)))
        except ValueError:notice('Nhập ngày YYYY-MM-DD, ngày bắt đầu trước ngày kết thúc.');return
        self.trail=[0];self.load()
    def load(self):
        self.serial+=1;serial=self.serial
        tbl,where,args,cur=self.tbl,self.where,self.values,self.trail[-1]
        self.prev['state']=self.next['state']='disabled'
        self.summary['text']='Đang truy vấn…'
        def query():
            with sqlite3.connect(m.HOME/'gateway.sqlite3') as read:
                sql=m.SQL[tbl].replace('select ','select rowid,',1)
                q=read.execute(sql+where+' and rowid < ? order by rowid desc limit 51',args+[cur or 9223372036854775807])
                rows=q.fetchall();names=[x[0] for x in q.description][1:]
                count=read.execute('select count(*) from '+tbl+where,args).fetchone()[0]
            return rows,names,count,m.database_info()
        def done(res):
            if serial!=self.serial:return
            if isinstance(res,str):
                self.summary.configure(text='Lỗi SQLite • '+res[:84]);return
            rows,names,count,info=res
            self.tree.delete(*self.tree.get_children());self.tree['columns']=names
            labels=dict(laptop_time='Laptop nhận',rtc='RTC đo',node='Node',seq='SEQ',temp_c='Nhiệt độ °C',rh='Độ ẩm %',uptime='Uptime ms',kind='Sự kiện',event_id='Mã',mv='ADC mV')
            labels.update(ain0_mv='AIN0 (mV)',ain1_mv='AIN1 (mV)',adc0_mv='ADC0 (mV)',adc1_mv='ADC1 (mV)',power_mv='Nguồn (mV)',rail_mv='+5VD (mV)',level='Trạng thái',log='ID thẻ',mode='Kết nối',power='Nguồn',pending='Chờ gửi',source='Loại gói',radio='Wi-Fi')
            for name in names:
                self.tree.heading(name,text=labels.get(name,name.replace('_',' ').upper()))
                self.tree.column(name,width=220 if name=='rtc' else 170 if name in ('laptop_time','kind','log') else 113,anchor='center')
            self.tree.tag_configure('alt',background=self.sub);self.tree.tag_configure('alarm',foreground=self.red)
            for i,row in enumerate(rows[:50]):
                tags=['alt'] if i%2 else []
                if 'POWER_WARNING' in row or 'WARNING' in row:tags.append('alarm')
                self.tree.insert('','end',values=['—' if val is None else f'{val:.2f}' if name in ('temp_c','rh') else val for name,val in zip(names,row[1:])],tags=tags)
            self.cursor=rows[49][0] if len(rows)>50 else 0
            self.next['state']='normal' if self.cursor else 'disabled'
            self.prev['state']='normal' if len(self.trail)>1 else 'disabled'
            for label,val in zip(self.metrics_text,[f"{info[k]:,}" for k in ('samples','analog','events')]+[size(info['size'])]):label['text']=val
            source=f"SQLite {size(info['size'])}   •   Trống {size(info['free'])}"
            self.summary['text']=f"{count:,} bản ghi   /   Trang {len(self.trail)}   •   {source}   •   Lọc theo "+('RTC' if tbl=='analog' else 'giờ nhận')
        self.run(query,done)
    def export(self,sync=False):
        if sync:sql="select datetime(d.synced,'unixepoch','localtime') as synced,node,s.seq,uptime,temp_c,rh,rtc from sd_log d join samples s on d.seq=s.seq order by s.seq";args=[]
        else:sql=m.SQL[self.tbl]+self.where+' order by rowid';args=self.values
        path=filedialog.asksaveasfilename(defaultextension='.csv',initialfile='GW001_'+timestamp()+'.csv')
        if not path:return
        if Path(path).suffix.lower()!='.csv':return notice('Chọn đuôi .csv')
        def write():
            with sqlite3.connect(m.HOME/'gateway.sqlite3') as db,open(path,'w',encoding='utf-8-sig',newline='') as f:
                q=db.execute(sql,args);w=csv.writer(f);w.writerow([col[0] for col in q.description]);w.writerows(q)
            return path
        self.run(write,lambda p:messagebox.showinfo('CSV','Đã xuất '+p))
    def backup(self):
        path=filedialog.asksaveasfilename(defaultextension='.sqlite3',initialfile='GW001_'+timestamp()+'.sqlite3')
        if not path:return
        if Path(path).suffix.lower()!='.sqlite3':return notice('Chọn đuôi .sqlite3')
        if Path(path).resolve()==(m.HOME/'gateway.sqlite3').resolve():return notice('Chọn file sao lưu khác.')
        def save():
            with sqlite3.connect(m.HOME/'gateway.sqlite3') as src,sqlite3.connect(path) as dest:src.backup(dest,pages=256)
            return path
        self.run(save,lambda p:messagebox.showinfo('SQLite','Đã sao lưu '+p))
    def tick(self):
        try:
            while not self.ui.empty():
                fn,arg=self.ui.get();fn(arg)
            self.update()
        finally:self.root.after(450,self.tick)
    def update(self):
        with m.LOCK:
            m.expire()
            d=copy.deepcopy(m.state)
        now=time.time();s=self.s=d['status'];p=d['power'];j=d['job'];o=d['ota']
        fresh=now-s.get('ts',0)<8;online=now-d['last']<8
        valid=p.get('source') in ('POWER','STATUS') and now-p['ts']<(2 if p['source']=='POWER' else 5)
        alert=p.get('level')=='WARNING'
        active=o.get('phase') in m.busy
        ready=fresh and valid and s.get('extended') and p.get('level')=='NORMAL' and not active
        self.clock['text']=dt(now)
        self.badge.configure(text='●  CẢNH BÁO NGUỒN' if alert else '●  TRỰC TUYẾN' if online else '●  NGOẠI TUYẾN',fg=self.red if alert else self.teal if online else self.muted)
        info='Đang chờ gateway kết nối' if not online else 'Nhận gần nhất   '+dt(d['last'])
        if d['listener']=='busy':info=d.get('bind_error','Chưa mở được TCP 5000.')
        if alert:info='Cảnh báo sụt nguồn   •   '+dt(p['ts'])+('   /   Chưa có mẫu mới' if not valid else '')
        self.status['text']=(d.get('error') or d['archive'].get('error') or info)[:95]
        self.dbfoot.configure(text='TCP 5000    /    GW001     •     SQLite  /  Laptop',fg=MINT)
        if self.page==2:return
        if self.page==1:
            reading=j.get('phase')=='reading'
            for i,(sz,b) in enumerate(self.fileRows):
                length=(s.get('files',[])+[-1]*5)[i]
                sz['text']=size(length)
                b['state']='normal' if ready and not reading and s.get('sd') and length>0 else 'disabled'
            a=d['archive']
            self.sync['text']=('SD   /   4 × 16 KiB' if s.get('window') else 'Truyền nhị phân  •  16 KiB' if s.get('burst') else 'Truyền nhị phân  •  4 KiB' if s.get('fast') else 'Chế độ cũ  •  768 B' if fresh else 'Chờ STATUS')+'\n\nRS485   SEQ {}   /   ACK {}\nChờ gửi   {} mẫu\nAI + RTC   {} / {}'.format(s.get('seq','—'),s.get('ack','—'),s.get('pending','—'),a.get('seq','—'),a.get('total','—'))
            self.filename['text']=j.get('name','Chọn tệp cần đọc')
            self.stop['state']='normal' if reading else 'disabled'
            self.save['state']='normal' if j.get('phase')=='ready' else 'disabled'
            if j:
                pct=j['pos']*100/j['size'];self.progress['value']=pct
                speed=j['pos']/max(.01,(now if reading else j['updated'])-j['started'])
                phase={'reading':'Đang tải','timeout':'Hết giờ','cancelled':'Đã hủy','ready':'Hoàn tất','error':'Lỗi đọc / ghi'}[j['phase']]
                self.detail['text']=f"{phase}    {pct:.1f}%    {size(j['pos'])} / {size(j['size'])}    {size(speed)}/s"
                key=(j['id'],min(j['pos'],16384))
                if key!=self.peek:
                    if j['pos']:
                        try:self.preview_file(m.HOME/(j['name'] if j['phase']=='ready' else 'sd.part'))
                        except OSError:return
                    else:self.preview.configure(state='normal');self.preview.delete('1.0','end');self.preview.configure(state='disabled')
                    self.peek=key
            return
        nodes=dict(sorted(d['panels'].items()));self.make_nodes(nodes);self.refresh_history(nodes)
        data={n:x for n,x in d['nodes'].items() if n in nodes and 0<=now-x[5]<8}
        self.count['text']=f'RS485    /    {len(data)} TRÊN {len(nodes)} NODE ĐANG GỬI'
        for n,(badge,t,h,meta) in self.cards.items():
            x=data.get(n)
            badge.configure(text='●  LIVE' if x else '○  Chờ mẫu',fg=self.teal if x else self.muted)
            t['text']=(f'{x[2]:.2f}' if x else '—')+' °C';h['text']=(f'{x[3]:.1f}' if x else '—')+' %RH'
            meta['text']=f'ID {n:02d}   •   '+(f'SEQ {x[0]}   •   {dt(x[5])}' if x else 'Chưa có LIVE trong 8 giây')
        ai=d.get('ai') if fresh and not alert else None
        for i,(val,raw) in enumerate(self.ais):
            val['text']=volt(ai[i] if ai else None)+' V';raw['text']='ADC    '+volt(ai[i+2] if ai else None)+' V'
        pending=d['command'].get('phase')=='queued'
        self.wifi.configure(text='Tắt Wi-Fi' if s.get('radio') else 'Bật Wi-Fi',state='normal' if ready and not pending else 'disabled')
        self.ota['state']='normal' if ready and m.wifi_ota_ready(s,d.get('wifi',False)) and j.get('phase')!='reading' and not pending else 'disabled'
        mv=p.get('mv') if valid else None
        vals=[s.get('mode','—'),s.get('ip','—'),s.get('fw','—'),s.get('wifi_ip') if s.get('joined') else 'Chờ IP' if s.get('radio') else 'Tắt' if s.get('extended') else '—',
              'Cảnh báo' if alert else 'Bình thường' if valid and p.get('level')=='NORMAL' else 'Chờ mẫu',volt(mv*2 if valid else None)+' V',volt(mv)+' V',
              'Sẵn sàng' if s.get('sd') else 'Lỗi',str(s.get('seq'))+' / '+str(s.get('ack')),str(s.get('pending'))]
        for i,(item,val) in enumerate(zip(self.info.values(),vals)):
            item.configure(text=val if fresh or 4<=i<=6 else '—',fg=self.red if alert and 4<=i<=6 else self.teal if i in (0,4,7) and fresh and (i!=7 or s.get('sd')) else self.fg)
        note='Mở ··· để đổi tên hoặc bỏ node.' if s.get('fast') else 'Firmware cũ chỉ hỏi ID 1 và 2. Nạp bản Station để đổi danh sách trên bo.' if fresh else 'Chờ gateway gửi STATUS qua Ethernet hoặc Wi-Fi.'
        if fresh and s.get('fast') and d['configured'] and s['poll']!=sorted(nodes):note='Không lưu được ID trên bo.' if d.get('poll_fail') else 'Chờ bo xác nhận danh sách ID…'
        if fresh and not s.get('wifi_ota'):note='OTA Wi-Fi: cần nạp firmware mới qua USB lần đầu.'
        elif fresh and not s.get('joined'):note='OTA Wi-Fi: bật Wi-Fi và chờ Gateway có địa chỉ IP.'
        elif fresh and not d.get('wifi'):note='OTA Wi-Fi: kiểm tra laptop đã mở TCP 5000 trên IP Wi-Fi.'
        if pending:note='Đang chuyển Wi-Fi…'
        if d['command'].get('phase') in ('failed','expired'):note='Đổi Wi-Fi chưa thành công. Kiểm tra GW_Config.h.'
        if o:
            pct=100*o.get('pos',0)/max(1,o.get('size',1))
            if o.get('phase')!='done':pct=min(pct,99)
            note=o.get('message','')+f"   {pct:.0f}%"
            if o.get('phase')=='boot':
                note+=f" · Còn {max(0,int(o.get('until',0)-m.clock()))} s"

        self.tip['text']=note

def main():
    if os.name=='nt':
        import ctypes
        ctypes.windll.user32.SetProcessDPIAware()
        mutex=ctypes.windll.kernel32.CreateMutexW(None,False,'Local\\GW001StationDesktop')
        if ctypes.windll.kernel32.GetLastError()==183:
            messagebox.showinfo('GW001 Station','Ứng dụng đang chạy. Hãy mở lại từ thanh tác vụ.');return
    root=tk.Tk()
    try:
        m.HOME=Path(sys.argv[0]).resolve().parent/'data'
        if os.name=="nt":
            import zipfile
            if zipfile.is_zipfile(sys.argv[0]):
                m.HOME.mkdir(exist_ok=True)
                with zipfile.ZipFile(sys.argv[0]) as app: ico=app.read("station.ico")
                (m.HOME/"station.ico").write_bytes(ico)
                try: root.iconbitmap(str(m.HOME/"station.ico"))
                except tk.TclError: pass
        m.setup();store=m.Store()
        ui=Station(root)
        threading.Thread(target=listen,args=(store,),daemon=True).start()
        root.mainloop()
    except Exception:
        notice(traceback.format_exc());raise
if __name__=='__main__':main()
