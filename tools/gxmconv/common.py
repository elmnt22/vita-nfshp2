path=sys.argv[1]
s=open(path,encoding='utf-8').read()
def rep(old,new,count=1):
    global s
    n=s.count(old)
    if n!=count:
        raise SystemExit('expected %d got %d: %r'%(count,n,old[:160]))
    s=s.replace(old,new)
def span(start,end,new):
    global s
    a=s.find(start)
    if a<0 or s.find(start,a+1)>=0:raise SystemExit('start not unique: %r'%start[:160])
    b=s.find(end,a)
    if b<0:raise SystemExit('end missing: %r'%end[:160])
    b=s.find('\n',b+len(end)-1)+1
    if new and not new.endswith('\n'):new+='\n'
    s=s[:a]+new+s[b:]
def save():
    open(path,'w',encoding='utf-8').write(s)
    print(sys.argv[0],'ok')
