package com.gibox.tool;

import java.io.*;
import java.nio.*;
import java.nio.file.Files;
import java.util.*;

public final class ConversionTest {
    private static void check(boolean ok){if(!ok)throw new AssertionError();}
    private static ConversionTextures.Plan plan(File f,boolean flip){
        return new ConversionTextures.Plan(f,ConversionTextures.MODEL,false,0,GpuTextures.COLOR,flip,false,0,null);
    }
    public static void main(String[] args)throws Exception{
        File root=Files.createTempDirectory("conversion-test").toFile(),cache=new File(root,"cache");
        try{
            File mislabeled=new File(root,"packed.dds");
            try(DataOutputStream data=new DataOutputStream(new FileOutputStream(mislabeled))){
                data.writeShort(0xffd8);data.writeShort(0xffe1);data.writeShort(4098);data.write(new byte[4096]);
                data.writeShort(0xffc2);data.writeShort(11);data.writeByte(8);data.writeShort(20);data.writeShort(256);
                data.write(new byte[]{1,1,17,0});
            }
            check(ConversionTextures.supported("ramp.JPEG")&&ConversionTextures.supported("image.jpg"));
            check(ConversionTextures.jpeg(ConversionTextures.header(mislabeled)));
            check(Arrays.equals(ConversionTextures.jpegSize(mislabeled),new int[]{256,20}));
            Map<String,Object> description=new HashMap<>();TextureDiag.header(mislabeled,description);
            check("jpeg".equals(description.get("kind"))&&description.get("width").equals(256));
            Files.write(mislabeled.toPath(),new byte[]{-1,-40,-1,-32,0,1});
            try{ConversionTextures.jpegSize(mislabeled);throw new AssertionError("invalid JPEG segment");}
            catch(IOException expected){}
            String typo="[TextureOverrideX]\nhash=12345678\nps-t0 = ResourceMap\n[ResourcMap]\nfilename=Map.dds\n";
            check(ModConfig.conversionSource(typo).contains("[resourcemap]"));
            String conflict=typo+"[ResourceMap]\nfilename=other.dds\n";
            check(ModConfig.conversionSource(conflict).equals(conflict));
            check(ModConfig.conversionSource(typo+typo).equals(typo+typo));
            // Auxiliary PC registers do not displace the base color or mask.
            int[] swapped={1,0,-1};
            check("diffuse".equals(ModelConverter.materialRole(3,false,1,0,swapped)));
            check("lightmap".equals(ModelConverter.materialRole(3,false,0,0,swapped)));
            check("diffuse".equals(ModelConverter.materialRole(1,false,0,0,swapped)));
            check("normal".equals(ModelConverter.materialRole(7,true,0,0,new int[]{2,0,1})));
            check("diffuse".equals(ModelConverter.materialRole(15,false,0,15)));
            check("lightmap".equals(ModelConverter.materialRole(7,false,1,15)));
            check("unknown".equals(ModelConverter.materialRole(7,false,2,7)));
            check("normal".equals(ModelConverter.materialRole(7,true,0,7)));
            check("normal".equals(ModelConverter.materialRole(15,false,0,7)));
            File png=new File(root,"colors.png");
            try(DataOutputStream data=new DataOutputStream(new FileOutputStream(png))){
                data.writeLong(0x89504e470d0a1a0aL);
                data.writeInt(13);data.writeInt(0x49484452);data.writeInt(56);data.writeInt(23);data.write(new byte[9]);
                data.writeInt(65536);data.writeInt(0x69434350);data.write(new byte[65540]);
                data.writeInt(4);data.writeInt(0x67414d41);data.writeInt(100000);data.writeInt(0);
                data.writeInt(16384);data.writeInt(0x49444154);
            }
            byte[] tags=ConversionTextures.header(png);
            check(tags.length<128&&GpuTextures.pngColor(tags,0)==1&&ByteBuffer.wrap(tags).getInt(16)==56);
            File ini=new File(root,"main.ini");
            String source="[Constants]\nglobal $v = 0\n[KeyOne]\ntype = cycle\nkey = A\n$v = 0,1,2,3\n"
                +"[TextureOverrideTest]\nhash = 12345678\nif $v == 1\nhandling = skip\nendif\n";
            Files.write(ini.toPath(),source.getBytes("UTF-8"));
            ModelConverter.Ini parsed=new ModelConverter.Ini(root,ini);
            Map<Integer,Integer> alias=ModelConverter.equivalentChoices(parsed,Arrays.asList("$v")).get("$v");
            check(alias.get(2)==0&&alias.get(3)==0&&!alias.containsKey(1)&&parsed.choices.get("$v").size()==4);
            Files.write(ini.toPath(),(source+"drawindexed = 3, $v * 3, 0\n").getBytes("UTF-8"));
            check(ModelConverter.equivalentChoices(new ModelConverter.Ini(root,ini),Arrays.asList("$v")).isEmpty());
            ModelConverter.TextureDecoder decoder=new ModelConverter.TextureDecoder(){
                public File cacheRoot(){return cache;}
                public byte[] decode(byte[] b){throw new AssertionError("used Java heap for image");}
            };
            check(GpuTextures.astcBlock(GpuTextures.COLOR,GpuTextures.DEFAULT_COMPRESSION)==6);
            check(GpuTextures.astcBlock(GpuTextures.NORMAL,GpuTextures.DEFAULT_COMPRESSION)==4);
            check(GpuTextures.astcBlock(GpuTextures.UI,GpuTextures.DEFAULT_COMPRESSION)==4);
            List<Integer> levels=GpuTextures.COMPRESSION_LEVELS;
            check(levels.size()==8&&levels.get(0)==0&&levels.get(levels.size()-1)==100);
            check(levels.contains(GpuTextures.DEFAULT_COMPRESSION));
            check(GpuTextures.compressionStep(5)==GpuTextures.compressionStep(10));
            for(int step=0;step<levels.size();step++){
                check(GpuTextures.compressionStep(levels.get(step))==step);
                if(step>0)check(levels.get(step)>levels.get(step-1));
            }
            for(int role=0;role<=3;role++){
                int prev=0;
                for(int rate=0;rate<=100;rate++){
                    int side=GpuTextures.astcBlock(role,rate);
                    check(side==GpuTextures.astcBlock(role,levels.get(GpuTextures.compressionStep(rate))));
                    check(side>=prev&&side<=(role==GpuTextures.COLOR?12:6));
                    check((side==0)==(role==GpuTextures.EXACT||rate==0));
                    prev=side;
                }
            }
            List<Integer> progress=new ArrayList<>();
            List<String> stages=new ArrayList<>();
            ConversionProgress job=new ConversionProgress(2,(s,v)->{stages.add(s);progress.add(v);});
            File a=new File(root,"原始.dds"),b=new File(root,"alias.DDS");
            ByteBuffer dds=ByteBuffer.allocate(164).order(ByteOrder.LITTLE_ENDIAN);
            dds.putInt(0,0x20534444).putInt(4,124).putInt(12,4).putInt(16,4).putInt(76,32).putInt(80,4)
                .putInt(84,0x30315844).putInt(128,98).putInt(132,3).putInt(140,1).put(148,(byte)64);
            Files.write(a.toPath(),dds.array()); Files.copy(a.toPath(),b.toPath());
            check(Control.sameAsset(a,()->new FileInputStream(b)));
            ConversionTextures.Entry first=plan(a,false).prepare(decoder,job,52);
            check(!first.hit&&first.m[2]==4&&first.m[3]==4&&stages.get(0).contains("BC7"));
            ConversionTextures.Entry second=plan(b,false).prepare(decoder,job,55);
            check(second.hit&&second.dir.equals(first.dir));
            try(ModelConverter.BlobWriter blob=new ModelConverter.BlobWriter(new File(root,"model.bin"))){
                Map<String,Object> row=first.model(blob);
                long size=blob.size;
                check(second.model(blob)==row&&size>0&&blob.size==size);
            }
            ConversionTextures.Entry flipped=plan(a,true).prepare(decoder,null,0);
            check(flipped.hit&&!flipped.dir.equals(first.dir)&&flipped.m[13]==0);
            class Configured implements ModelConverter.TextureDecoder {
                int rate=50;
                public boolean gpuAllowed(){return true;}
                public int compression(){return rate;}
                public File cacheRoot(){return cache;}
                public byte[] decode(byte[] data){throw new AssertionError();}
                public void convertFile(byte[] source,byte[] target,int[] opts,int[] meta)throws Exception{
                    check(opts[9]==GpuTextures.astcBlock(GpuTextures.COLOR,rate));
                    ConversionIO.texture(source,target,opts,meta);
                }
            }
            Configured configured=new Configured();
            ConversionTextures.Entry standard=plan(a,false).prepare(configured,null,0);
            configured.rate=100;
            ConversionTextures.Entry coarse=plan(a,false).prepare(configured,null,0);
            check(!coarse.hit&&!coarse.dir.equals(standard.dir));
            configured.rate=0;
            check(plan(a,false).prepare(configured,null,0).dir.equals(first.dir));
            configured.rate=GpuTextures.DEFAULT_COMPRESSION;
            ConversionTextures.Entry reset=plan(a,false).prepare(configured,null,0);
            check(reset.hit&&reset.dir.equals(standard.dir));
            long stamp=b.lastModified();
            dds.put(154,(byte)1);Files.write(b.toPath(),dds.array());check(b.setLastModified(stamp));
            check(!Control.sameAsset(a,()->new FileInputStream(b)));
            check(!plan(b,false).prepare(decoder,null,0).hit);
            byte[] good=Files.readAllBytes(first.payload(0).toPath()),bad=good.clone();bad[0]^=42;
            Files.write(first.payload(0).toPath(),bad);
            check(!plan(a,false).prepare(decoder,null,0).hit);
            check(Arrays.equals(good,Files.readAllBytes(first.payload(0).toPath())));
            first.standalone(root,"out","Resource",Json.of("file","x.dds"));
            check(new File(root,"out.rgba").length()==64);
            job.item(1);
            // Larger than the test JVM's entire heap, with a real 4096x4096 RGBA payload.
            dds.putInt(12,4096).putInt(16,4096).putInt(80,65).putInt(84,0).putInt(88,32)
                .putInt(92,255).putInt(96,65280).putInt(100,16711680).putInt(104,0xff000000);
            try(RandomAccessFile file=new RandomAccessFile(b,"rw")){
                file.write(dds.array(),0,128); file.setLength(128+(64L<<20));
            }
            ConversionTextures.Entry big=plan(b,false).prepare(decoder,job,52);
            check(big.m[2]<=1024&&big.m[3]<=1024&&big.m[7]>0);
            job.report("done",100);
            for(int i=1;i<progress.size();i++)check(progress.get(i)>=progress.get(i-1));
            check(progress.get(progress.size()-1)==100);
            ConversionIO.trim(ConversionIO.path(cache),0);check(!first.dir.exists());
            System.out.println("Rust/JNI conversion: PASS (BC7, SHA identity, repair, dedup, 64 MiB DDS with small heap, progress)");
        }finally{ModelConverter.remove(root);}
    }
}
