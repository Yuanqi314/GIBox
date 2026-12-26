package com.gibox.tool;

import java.io.File;
import java.io.ByteArrayInputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.List;

/** Installation is a shared catalog transaction. An invalid update must not replace an existing catalog. */
public final class ExternalLibrariesTest {
    private static void require(boolean passed){if(!passed)throw new AssertionError();}

    public static void main(String[] args)throws Exception {
        File root=Files.createTempDirectory("gibox-external-library-").toFile();
        try{
            File app=new File(root,"app");
            require(app.mkdir());
            File cn=new File(root,"cn/GIBox"),global=new File(root,"global/GIBox");
            List<File> games=Arrays.asList(cn,global);
            ExternalLibraries libs=new ExternalLibraries(app);
            ModelConverter.TextureDecoder decoder=unused->ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(1).putInt(1).putInt(-1).array();
            ExternalLibraries.Source pack=dest->{
                File folder=new File(dest,"Demo/UI");
                require(folder.mkdirs());
                Files.write(new File(folder,"Panel.ini").toPath(),("namespace = Shared\\Menu\n"+
                    "[CommandListRun]\nps-t100 = ResourceIcon\n"+
                    "[ResourceIcon]\nfilename = Mods/Demo/UI/icon.png\n").getBytes(StandardCharsets.UTF_8));
                Files.write(new File(folder,"icon.png").toPath(),new byte[]{1,2,3});
            };
            require(libs.change("Shared Menu",pack,false,games,decoder,new StringBuilder()).isEmpty());
            require(libs.names().equals(Arrays.asList("Shared Menu")));
            File catalog=new File(cn,".vulkan-managed-libraries/texture.json");
            byte[] before=Files.readAllBytes(catalog.toPath());
            String manifest=new String(before,StandardCharsets.UTF_8);
            require(manifest.contains("Mods\\\\Demo\\\\UI\\\\Panel.ini")&&manifest.contains("resource\\\\shared\\\\menu\\\\icon"));
            require(Arrays.equals(before,Files.readAllBytes(new File(global,".vulkan-managed-libraries/texture.json").toPath())));
            try {
                libs.change("Shared Menu",File::mkdir,true,games,decoder,new StringBuilder());
                throw new AssertionError("invalid update accepted");
            } catch (IllegalArgumentException expected){require(Arrays.equals(before,Files.readAllBytes(catalog.toPath())));}
            File later=new File(root,"later/GIBox");
            require(libs.deploy(Arrays.asList(later)).isEmpty());
            require(Arrays.equals(before,Files.readAllBytes(new File(later,".vulkan-managed-libraries/texture.json").toPath())));
            require(libs.change("Shared Menu",null,true,games,decoder,new StringBuilder()).isEmpty());
            require(libs.names().isEmpty());
            require(!new String(Files.readAllBytes(catalog.toPath()),StandardCharsets.UTF_8).contains("Panel.ini"));
            byte[] script="namespace = Standalone\n[CommandListRun]\n$flag = 1\n[Constants]\nglobal $flag = 0\n".getBytes(StandardCharsets.UTF_8);
            ExternalLibraries.Source single=target->ExternalLibraries.copyIni(target,"Helper.INI",new ByteArrayInputStream(script));
            require(libs.change("Helper",single,false,games,decoder,new StringBuilder()).isEmpty());
            File saved=new File(libs.sources(),"Helper/Helper.INI");
            require(Arrays.equals(script,Files.readAllBytes(saved.toPath())));
            byte[] one=Files.readAllBytes(catalog.toPath());
            require(new String(one,StandardCharsets.UTF_8).contains("Helper.INI"));
            require(Arrays.equals(one,Files.readAllBytes(new File(global,".vulkan-managed-libraries/texture.json").toPath())));
            for(String bad:Arrays.asList("../Helper.ini","empty.ini","large.ini")){
                byte[] bytes=bad.equals("empty.ini")?new byte[0]:bad.equals("large.ini")?new byte[ModConfig.MAX_INI_BYTES+1]:script;
                try{
                    libs.change("Helper",target->ExternalLibraries.copyIni(target,bad,new ByteArrayInputStream(bytes)),true,games,decoder,new StringBuilder());
                    throw new AssertionError("invalid INI accepted");
                }catch(java.io.IOException|IllegalArgumentException expected){
                    require(Arrays.equals(one,Files.readAllBytes(catalog.toPath()))&&Arrays.equals(script,Files.readAllBytes(saved.toPath())));
                }
            }
            byte[] newer="[Constants]\nglobal $flag = 1\n".getBytes(StandardCharsets.UTF_8);
            require(libs.change("Helper",target->ExternalLibraries.copyIni(target,"Helper.INI",new ByteArrayInputStream(newer)),
                true,games,decoder,new StringBuilder()).isEmpty());
            require(Arrays.equals(newer,Files.readAllBytes(saved.toPath())));
            System.out.println("Public libraries: PASS (retained source tree, shared deployment, rollback, and delete)");
        }finally{ModelConverter.remove(root);}
    }
}
