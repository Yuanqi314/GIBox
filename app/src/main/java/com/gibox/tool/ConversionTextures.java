package com.gibox.tool;

import java.io.*;
import java.nio.*;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.*;

/** Only metadata and paths cross the Java boundary. Native image buffers die before a job returns. */
final class ConversionTextures {
    static final int MODEL=0,TEXTURE=1,UI=2;
    private static final Object[] locks=new Object[32];
    static {Arrays.setAll(locks,i->new Object());}
    private static final Object memory=new Object();
    private static long reserved;
    private static int working;
    private static final long MIB=1L<<20;
    // Cache files are private to the app. Trim only between jobs.
    private static int sessions;
    private static volatile boolean dirty;
    static synchronized void begin(){sessions++;}
    static synchronized void end(File dir){
        if(--sessions==0&&dirty&&dir!=null&&dir.isDirectory()){
            dirty=false;
            ConversionIO.trim(ConversionIO.path(dir),Math.min(1024*MIB,dir.getUsableSpace()/12));
        }
    }
    private static long budget(ModelConverter.TextureDecoder decoder){
        Runtime heap=Runtime.getRuntime();
        long headroom=heap.maxMemory()-heap.totalMemory()+heap.freeMemory();
        long available=decoder.availableBytes();
        if(headroom<32*MIB)return 0;
        return Math.max(0,Math.min(Math.min(512*MIB,headroom*2),available/5));
    }
    private static void acquire(ModelConverter.TextureDecoder decoder,long cost)throws Exception{
        synchronized(memory){
            while(working>0&&(working>=3||cost>budget(decoder)-reserved))memory.wait(500);
            working++;reserved+=cost;
        }
    }
    private static void release(long cost){
        synchronized(memory){working--;reserved-=cost;memory.notifyAll();}
    }
    static boolean jpeg(byte[] bytes){
        return bytes.length>=3&&(bytes[0]&255)==255&&(bytes[1]&255)==216&&(bytes[2]&255)==255;
    }
    static boolean dds(byte[] bytes){
        return bytes.length>=4&&bytes[0]=='D'&&bytes[1]=='D'&&bytes[2]=='S'&&bytes[3]==' ';
    }
    private static boolean jpeg(String name){
        String ext=name.toLowerCase(Locale.ROOT);
        return ext.endsWith(".jpg")||ext.endsWith(".jpeg");
    }
    static boolean supported(String name){
        String ext=name.toLowerCase(Locale.ROOT);
        return ext.endsWith(".dds")||ext.endsWith(".png")||jpeg(ext);
    }
    // JPEG dimensions are in a variable-position SOF segment. Skip metadata
    // without allocating it, so the memory reservation precedes pixel decoding.
    static int[] jpegSize(File file)throws IOException{
        try(DataInputStream in=new DataInputStream(new BufferedInputStream(new FileInputStream(file)))){
            if(in.readUnsignedShort()!=0xffd8)throw new IOException("JPEG 文件头无效："+file.getName());
            for(int i=0;i<65536;i++){
                if(in.readUnsignedByte()!=0xff)break;
                int marker;
                do{marker=in.readUnsignedByte();}while(marker==0xff);
                if(marker==0xda||marker==0xd9||marker==0)break;
                if(marker==1||(marker>=0xd0&&marker<=0xd7))continue;
                int size=in.readUnsignedShort()-2;
                if(size<0)break;
                if(marker>=0xc0&&marker<=0xcf&&marker!=0xc4&&marker!=0xc8&&marker!=0xcc){
                    if(size<6)break;
                    in.readUnsignedByte();
                    int h=in.readUnsignedShort(),w=in.readUnsignedShort(),channels=in.readUnsignedByte();
                    if(channels==0||size!=6+3*channels||w==0||h==0)break;
                    return new int[]{w,h};
                }
                while(size>0){
                    int n=in.skipBytes(size);
                    if(n==0)throw new EOFException();
                    size-=n;
                }
            }
        }catch(EOFException e){throw new IOException("JPEG 文件头不完整："+file.getName(),e);}
        throw new IOException("无法读取 JPEG 尺寸："+file.getName());
    }
    static byte[] header(File file)throws IOException{
        try(DataInputStream in=new DataInputStream(new BufferedInputStream(new FileInputStream(file)))){
            in.mark(8);
            boolean png=file.length()>=8&&in.readLong()==0x89504e470d0a1a0aL;
            in.reset();
            if(!png){
                byte[] bytes=new byte[(int)Math.min(file.length(),148)];
                in.readFully(bytes);return bytes;
            }
            // The first IDAT or embedded profile can be larger than a header buffer.
            // Retain only the dimensions and color tags consumed by the existing readers.
            ByteArrayOutputStream tags=new ByteArrayOutputStream(128);
            DataOutputStream out=new DataOutputStream(tags);
            long magic=in.readLong();
            Json.check(magic==0x89504e470d0a1a0aL,"PNG 文件头无效");
            out.writeLong(magic);
            for(int i=0;i<65536;i++){
                int n=in.readInt(),type=in.readInt();
                Json.check(n>=0&&n<=file.length(),"PNG 区块长度无效");
                if(type==0x49444154||type==0x49454e44)break;
                if((type==0x49484452&&n==13)||(type==0x73524742&&n==1)||(type==0x67414d41&&n==4)){
                    Json.check(tags.size()<1024,"PNG 重复颜色标记过多");
                    byte[] chunk=new byte[n+4];in.readFully(chunk);
                    out.writeInt(n);out.writeInt(type);out.write(chunk);
                }else{
                    int remaining=n+4;
                    while(remaining>0){
                        int skipped=in.skipBytes(remaining);
                        if(skipped==0)throw new EOFException("PNG 区块不完整");
                        remaining-=skipped;
                    }
                }
            }
            return tags.toByteArray();
        }
    }
    private static String format(ByteBuffer b,boolean dds){
        if(!dds)return "PNG";
        if(b.limit()>=128){
            int type=b.getInt(84);
            if(type==0x30315844&&b.limit()>=148){
                int dxgi=b.getInt(128);
                if(dxgi>=70&&dxgi<=84)return "BC"+(1+(dxgi-70)/3);
                if(dxgi>=94&&dxgi<=96)return "BC6H";
                if(dxgi>=97&&dxgi<=99)return "BC7";
            }
            if(type==0x31545844)return "BC1";
            if(type==0x33545844)return "BC2";
            if(type==0x35545844)return "BC3";
            if(type==0x31495441||type==0x55344342)return "BC4";
            if(type==0x32495441||type==0x55354342)return "BC5";
        }
        return "DDS";
    }
    static final class Plan {
        final File file;
        final boolean linear,flip,circle;
        final float aspect;
        final int color,use,mode;
        final String suppliedDigest;
        Plan(File file,int mode,boolean linear,int color,int use,boolean flip,boolean circle,float aspect,String digest){
            this.file=file;this.mode=mode;this.linear=linear;this.color=color;this.use=use;
            this.flip=flip;this.circle=circle;this.aspect=aspect;this.suppliedDigest=digest;
        }
        private static File directory(File root,String digest,int[] options)throws Exception{
            StringBuilder key=new StringBuilder("v1-").append(digest);
            // Reuse the existing cache for the default footprint and non-GPU conversions.
            for(int i=0;i<9;i++)key.append('-').append(Integer.toHexString(options[i]));
            if(options[7]!=0&&options[9]!=GpuTextures.astcBlock(options[3],GpuTextures.DEFAULT_COMPRESSION))
                key.append("-astc").append(options[9]);
            byte[] hash=java.security.MessageDigest.getInstance("SHA-256").digest(key.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
            StringBuilder name=new StringBuilder(64);
            for(byte part:hash)name.append(Integer.toHexString(256+(part&255)).substring(1));
            return new File(root,name.toString());
        }
        Entry prepare(ModelConverter.TextureDecoder decoder,ConversionProgress progress,int percent)throws Exception{
            Json.check(file.isFile()&&file.length()<=256*MIB,"贴图不存在或过大："+file.getName());
            Json.check(supported(file.getName()),"只支持 DDS、PNG 或 JPEG："+file.getName());
            long length=file.length(),stamp=file.lastModified();
            byte[] head=header(file);
            boolean dds=dds(head);
            int[] size=jpeg(head)?jpegSize(file):null;
            Json.check(dds||size!=null||(head.length>=8&&ByteBuffer.wrap(head).getLong()==0x89504e470d0a1a0aL),
                "无法识别贴图文件头："+file.getName());
            ByteBuffer b=ByteBuffer.wrap(head).order(dds?ByteOrder.LITTLE_ENDIAN:ByteOrder.BIG_ENDIAN);
            int w=size!=null?size[0]:head.length<24?0:b.getInt(16);
            int h=size!=null?size[1]:head.length<24?0:b.getInt(dds?12:20);
            String encoding=size!=null?"JPEG":format(b,dds);
            Json.check(w>0&&h>0&&w<=8192&&h<=8192,"贴图尺寸无效："+file.getName());
            int resolved=dds||size!=null||color!=0?color:GpuTextures.pngColor(head,0);
            int block=GpuTextures.astcBlock(use,decoder.compression());
            boolean gpu=(mode!=MODEL||block!=0)&&decoder.gpuAllowed();
            int[] options={dds?1:0,linear?1:0,resolved,use,flip?1:0,circle?1:0,Float.floatToIntBits(aspect),gpu?1:0,mode,block};
            String digest=suppliedDigest!=null?suppliedDigest:TextureIni.digest(file);
            File root=Objects.requireNonNull(decoder.cacheRoot());
            File dir=directory(root,digest,options);
            synchronized(locks[(digest.hashCode()&Integer.MAX_VALUE)%locks.length]){
                int[] meta=new int[32];
                if(dir.isDirectory()&&ConversionIO.cache(ConversionIO.path(dir),null,meta)){
                    dir.setLastModified(System.currentTimeMillis());
                    if(progress!=null)progress.report("正在复用 "+encoding+" 贴图缓存",percent);
                    return new Entry(dir,meta,aspect,true);
                }
                // The model path keeps one input plus the decoded image and its first
                // half-size mip. Subsequent mip generation/ASTC runs at <= 1024².
                long pixels=(long)w*h;
                long cost=mode==MODEL?24*MIB+length+pixels*6:
                    16*MIB+length*2+pixels*(gpu?24:10);
                acquire(decoder,cost);
                try{
                    if(progress!=null)progress.report("正在转换 "+encoding+" 贴图",percent);
                    Files.createDirectories(root.toPath());
                    dirty=true;
                    File tmp=Files.createTempDirectory(root.toPath(),"writing-").toFile();
                    try{
                        // A large job may have waited for another decode while the game was starting.
                        if(gpu&&!decoder.gpuAllowed()){
                            options[7]=0;
                            dir=directory(root,digest,options);
                            if(dir.isDirectory()&&ConversionIO.cache(ConversionIO.path(dir),null,meta))
                                return new Entry(dir,meta,aspect,true);
                        }
                        // A model effect can consume the same mask in both UV orientations.
                        // Reverse each decoded mip once, never flip compressed blocks.
                        boolean reused=false;
                        if(mode==MODEL&&flip&&options[7]==0){
                            int[] plain=options.clone();plain[4]=0;
                            File unflipped=directory(root,digest,plain);
                            if(unflipped.isDirectory())reused=ConversionIO.flip(ConversionIO.path(unflipped),ConversionIO.path(tmp),meta);
                        }
                        if(!reused)decoder.convertFile(ConversionIO.path(file),ConversionIO.path(tmp),options,meta);
                        Json.check(length==file.length()&&stamp==file.lastModified(),"转换期间贴图已更改："+file.getName());
                        Json.check(ConversionIO.cache(ConversionIO.path(tmp),ConversionIO.path(dir),meta),"贴图缓存校验或发布失败");
                        return new Entry(dir,meta,aspect,reused);
                    }finally{if(tmp.exists())ModelConverter.remove(tmp);}
                }finally{release(cost);}
            }
        }
    }

    static final class Entry {
        final File dir;
        final int[] m;
        final float aspect;
        final boolean hit;
        Entry(File dir,int[] m,float aspect,boolean hit){this.dir=dir;this.m=m;this.aspect=aspect;this.hit=hit;}
        File payload(int i){return new File(dir,Integer.toString(i));}
        void copy(int i,File out)throws IOException{ConversionIO.copy(payload(i),out,0,m[7+i*6]);}
        Map<String,Object> variant(int i,String file){
            int k=2+i*6;
            return Json.of("file",file,"width",m[k],"height",m[k+1],"mips",m[k+2],"colorSpace",m[k+3],"format",m[k+4]);
        }
        void variants(File root,Map<String,Object> row,boolean includeBlocks)throws IOException{
            List<Object> gpu=new ArrayList<>();
            for(int i=includeBlocks?1:2;i<5;i++){
                if(m[7+6*i]==0)continue;
                String name="gpu/"+dir.getName()+"-"+i+".bin";
                File output=new File(root,name);
                Files.createDirectories(output.getParentFile().toPath());
                if(!output.isFile()||output.length()!=m[7+6*i])copy(i,output);
                Map<String,Object> spec=variant(i,name);
                if(i>=2&&aspect>0)spec.put("fit",i-2);
                gpu.add(spec);
            }
            if(!gpu.isEmpty())row.put("gpu",gpu);
        }
        Map<String,Object> model(ModelConverter.BlobWriter blob)throws IOException{
            Map<String,Object> prior=blob.textures.get(dir.getName());if(prior!=null)return prior;
            Map<String,Object> t=Json.of("width",m[2],"height",m[3],"data",blob.put(payload(0),m[7]));
            if(m[4]>1)t.put("mips",m[4]);
            if(m[5]!=0)t.put("colorSpace",m[5]==1?"linear":"srgb");
            variants(blob.dir,t,true);blob.textures.put(dir.getName(),t);return t;
        }
        Map<String,Object> standalone(File root,String stem,String name,Map<String,Object> r)throws IOException{
            int length=m[2]*m[3]*4;
            ConversionIO.copy(payload(0),new File(root,stem+".rgba"),0,length);
            Map<String,Object> row=Json.of("resource",name,"file",stem+".rgba","width",m[2],"height",m[3],"bytes",(long)length,
                "source",Json.of("file",r.get("file"),"width",m[0],"height",m[1],"format",r.getOrDefault("format","")));
            if(m[5]!=0)row.put("colorSpace",m[5]);
            if(m[4]>1){
                ConversionIO.copy(payload(0),new File(root,stem+".mips"),length,m[7]-length);
                row.put("mips",m[4]);row.put("mipFile",stem+".mips");
            }
            if(m[13]>0){copy(1,new File(root,stem+".blocks"));row.put("blocks",variant(1,stem+".blocks"));}
            variants(root,row,false);return row;
        }
    }

    // Queue only paths and metadata. Serialization order follows the INI, independent of worker order.
    static final class Batch implements AutoCloseable {
        final Map<String,Future<Entry>> tasks=new LinkedHashMap<>();
        final ModelConverter.TextureDecoder decoder;
        final ConversionProgress progress=ConversionProgress.current.get();
        final ExecutorService pool;
        final Set<String> emitted=new HashSet<>();
        int done,hits;
        Batch(ModelConverter.TextureDecoder decoder){
            this.decoder=decoder;
            int cores=Runtime.getRuntime().availableProcessors();
            pool=Executors.newFixedThreadPool(Math.max(1,Math.min(3,cores/2)));
        }
        void add(String id,Plan plan){
            if(tasks.containsKey(id))return;
            tasks.put(id,pool.submit(()->{
                decoder.background();
                return plan.prepare(decoder,progress,52);
            }));
        }
        Entry get(String id)throws Exception{
            try{
                Entry entry=tasks.get(id).get();
                if(!emitted.add(id))return entry;
                done++;if(entry.hit)hits++;
                ConversionProgress.at("正在写入贴图 "+done+"/"+tasks.size(),52+33*done/Math.max(1,tasks.size()));
                return entry;
            }catch(ExecutionException e){
                if(e.getCause() instanceof Exception)throw (Exception)e.getCause();
                if(e.getCause() instanceof Error)throw (Error)e.getCause();
                throw e;
            }
        }
        public void close(){
            pool.shutdownNow();
            boolean interrupted=false;
            while(!pool.isTerminated()){
                try{pool.awaitTermination(1,TimeUnit.SECONDS);}catch(InterruptedException e){interrupted=true;}
            }
            if(interrupted)Thread.currentThread().interrupt();
        }
    }
}
