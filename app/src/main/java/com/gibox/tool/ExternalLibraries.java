package com.gibox.tool;

import java.io.*;
import java.nio.file.*;
import java.util.*;

/** Retains the original packages in private storage and publishes one compiled catalog per client. */
final class ExternalLibraries {
    private static final String PACK=".vulkan-managed-libraries";
    private final File live;

    interface Source { void copyTo(File target)throws Exception; }

    // Keep the original filename for implicit namespaces. Stage single files
    // through the same catalog transaction as archives, including on updates.
    static void copyIni(File target,String name,InputStream input)throws IOException{
        DocumentPaths.name(name);
        Json.check(name.toLowerCase(Locale.ROOT).endsWith(".ini"),"请选择 INI 文件");
        Files.createDirectory(target.toPath());
        try(OutputStream output=Files.newOutputStream(new File(target,name).toPath(),StandardOpenOption.CREATE_NEW)){
            byte[] chunk=new byte[8192];
            int total=0;
            for(int n;(n=input.read(chunk))!=-1;){
                total+=n;
                Json.check(total<=ModConfig.MAX_INI_BYTES,"INI 文件过大");
                output.write(chunk,0,n);
            }
            Json.check(total>0,"INI 文件为空");
        }
    }

    ExternalLibraries(File files){live=new File(files,"external-libraries");}
    File sources(){return new File(live,"Libraries");}

    synchronized List<String> names(){
        String[] names=new File(live,"Libraries").list((dir,name)->!name.startsWith(".")&&new File(dir,name).isDirectory());
        if(names==null)return Collections.emptyList();
        Arrays.sort(names,String.CASE_INSENSITIVE_ORDER);
        return Arrays.asList(names);
    }

    synchronized List<String> change(String name,Source source,boolean update,List<File> games,
                                     ModelConverter.TextureDecoder decoder,StringBuilder log)throws Exception{
        DocumentPaths.name(name);
        Json.check(!name.startsWith(".")&&name.length()<=128,"公共库名称无效");
        final List<String> installed=names();
        boolean exists=installed.contains(name);
        Json.check(exists==update,exists?"公共库已安装，请使用更新":"找不到要更新或删除的公共库");
        Json.check(update||installed.stream().noneMatch(name::equalsIgnoreCase),"公共库名称已被使用");
        final File stage=Files.createTempDirectory(live.getParentFile().toPath(),".libraries-").toFile();
        try{
            File sources=new File(stage,"Libraries");
            Files.createDirectory(sources.toPath());
            for(String previous:installed){
                if(!previous.equals(name))SharedMods.copy(new File(live,"Libraries/"+previous),new File(sources,previous),false);
            }
            if(source!=null){
                final File imported=new File(sources,name);
                source.copyTo(imported);
                Json.check(!ModConfig.allInis(imported).isEmpty(),"公共库中没有 INI");
            }
            File primary=games.get(0);
            TextureMod.buildComponents(sources,new File(stage,PACK),new File(primary,BundledLibraries.DIR+"/sources/Libraries"),
                new File(primary,"Libraries"),true,decoder,log);
            ModelConverter.commit(stage,live,true);
            return deploy(games);
        }finally{if(stage.exists())ModelConverter.remove(stage);}
    }

    synchronized List<String> deploy(List<File> games){
        final File source=new File(live,PACK);
        if(!new File(source,TextureMod.FILE).isFile())return Collections.emptyList();
        List<String> errors=new ArrayList<>();
        for(File game:games){
            try{SharedMods.deployLibraries(source,game);}
            catch(Exception error){errors.add(game.getParentFile().getName()+"："+error.getMessage());}
        }
        return errors;
    }
}
